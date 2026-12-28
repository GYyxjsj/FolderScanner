# 面试讲解提纲与常见追问

> 目标：能脱离源码，用 3 分钟讲清架构，用 1 分钟讲清一两个关键优化，并准确回答“为什么这样写”。

## 1. 三分钟项目介绍

1. **任务**：Windows 下递归扫描指定目录，实时通知当前文件/大小和汇总进度，可随时取消，结束后提供结果；仅用 Qt/Win32/STL/C++ 标准库。
2. **结构**：`ScanTask` 并发引擎 + `ScannerApi` C ABI 门面 + header-only C++ 包装 + Qt Widgets 演示程序；核心不依赖 Qt。
3. **线程**：目录队列、N 个工作线程、1 个进度线程、1 个协调线程。工作线程用 `FindFirstFileExW` 一次拿到文件元数据，路径写线程私有 arena，记录 32B POD；目录任务只保存扩展路径，子目录每 64 个一批入队。
4. **取消**：原子取消标志 + 条件变量唤醒；每个目录条目检查；等待函数等全部 worker 退出并 join 协调线程。
5. **内存与速度**：默认不排序，结果零拷贝分桶；进度分片 + 32 文件批量 flush；16k 文件 2 线程中位数在 1.1.0 同轮基准约 20.7 ms（旧版 22.7 ms，不同轮次绝对值为 13–23 ms 区间）。
6. **UI**：单按钮开始/停止、旧结果保留的局部重绘、可展开分页控制台、大结果集异步排序/筛选、自绘表头双箭头与细竖线、启动时 UAC、DWM 融合标题栏。
7. **质量**：先 SPEC 再编码；28 个黑盒/白盒/UI 自动化用例；基准、风险与安全文档；Git 标签从 `v0.1.0-spec` 到 `v1.1.0`；Bug 复盘与踩坑记录见根目录 `CHANGELOG.md`。

## 2. 高频追问与回答要点

### Q1：为什么核心不依赖 Qt，而是 C ABI + C++ 包装？

DLL 的消费者可能是 Qt、MFC、C# 或测试工具。跨 DLL 直接传 `std::wstring`/`std::function` 会绑定编译器、CRT 和 STL 版本；C ABI 只暴露 POD 结构体与函数指针，兼容性最好。C++ 包装用 RAII 和 `std::function` 提升易用性，但不跨边界传对象。代价是要在 `ScannerApi.cpp` 做缓冲截断复制和异常兜底。

### Q2：`struct_size` 怎么保证兼容？展示一下代码路径

`FS_Options` 与 `FS_Callbacks` 首字段都是 `uint32_t struct_size`。`ScannerApi.cpp` 中 `readVersionedField` 先 `memcpy` 出声明大小，只有 `declared_size >= offset + sizeof(T)` 才读取该字段，否则保默认值。新增 `on_file` 放在 `FS_Callbacks` 尾部，旧调用方传 5 字段结构体仍然合法。新增查询 `fs_task_access_denied_count` 用追加函数而不是改 `FS_Summary` 布局。

### Q3：为什么一个目录入队后不会出现“假完成”？

条件：`pending_dirs_.empty() && active_dirs_ == 0` 才置 `work_drained_`。`active_dirs_` 在取走目录时 +1，在扫描目录完成（包括把子目录入队）后才 -1；所以最后一个目录正在扫描时 `active_dirs_` 不为 0，不会提前通知 worker 退出。所有更新都在 `queue_mutex_` 下。

### Q4：取消为什么不会丢唤醒？

`cancel()` 先写 `cancel_requested_`（release），然后短暂获取 `queue_mutex_` 再 `notify_all`。worker 的 `wait(lock, predicate)` 在持锁下检查谓词；通知发生在持锁之后，所以不会出现 worker 已判断谓词为 false、尚未进入睡眠而通知丢失的窗口。

### Q5：结果是怎么存的？为什么说零拷贝？

每个工作线程有 `WorkerResults{arena, records}`：arena 是连续 `wchar_t`，`FileRecord` 只存 `path_offset/path_length/attributes/size/last_write_time`（32 字节）。线程结束后不再把所有桶复制成一个任务级数组；`fileAt(index)` 直接按桶遍历定位。只有设置 `FS_FLAG_SORT_RESULTS` 时生成 `SortedRef{bucket,index}` 索引并排序，路径文本仍留在原桶。这样取消了一次全量记录+路径复制，降低峰值内存，也把 16k 文件排序耗时从约 32 ms 降到 24.9 ms。

### Q6：为什么不每个文件更新一次共享进度？

因为每个文件都加锁、复制当前路径、取当前时间在 16k 文件、15 ms 级扫描里占比很高。现在工作线程只在 `WorkerResults` 里累加整数并记录最近文件在 arena 中的偏移；每 32 个文件或每扫描完一个目录才调用 `flushWorkerProgress` 加一次锁并复制一次最近路径。取消时 `scanDirectory` 返回后仍会 flush，保证最终统计正确。进度展示间隔默认 33 ms，本身也感知不到 31 个文件的滞后。

### Q7：多线程为什么有的场景反而更慢？

宽目录树（32 目录×500 文件）2 线程约 1.2× 加速；但 1000 个小目录（每目录 10 文件）或 `C:\Windows\System32` 上，单线程最快。原始 Win32 微基准同样退化，说明瓶颈是 NTFS 元数据锁/过滤驱动串行化，不是队列锁。因此自动线程数限制在 `clamp(hardware_concurrency, 2, 4)`，并公开基准说明，不承诺线性加速。

### Q8：`FindFirstFileExW` 参数为什么这么选？

`FindExInfoBasic` 不返回 8.3 短文件名的额外信息，降低每项开销；`FIND_FIRST_EX_LARGE_FETCH` 增大目录预读缓冲，减少内核往返。部分网络重定向器/旧文件系统对这两个选项返回 `ERROR_INVALID_PARAMETER`/`ERROR_NOT_SUPPORTED`/`ERROR_INVALID_FUNCTION`，`openFindHandle` 自动回退到 `FindExInfoStandard` + 0 flags。

### Q9：告警为什么只留 200 条？`access_denied_count` 呢？

告警文本占用内存且攻击者/损坏文件系统可能制造大量错误；限制 200 条明细能防止内存无界增长。`error_count_` 与 `access_denied_count_` 是原子计数，不受 200 条限制，用于展示“跳过 N 项”与判断权限问题。`warningAt` 越界返回 `FS_ERR_INDEX_OUT_OF_RANGE`。

### Q10：UI 启动时为什么要提权？取消 UAC 会怎样？

很多用户会扫描 `C:\Windows\System32`、程序目录等含受保护子目录的位置；普通权限下会跳过这些目录，结果不完整。`main.cpp` 在创建窗口前用 `OpenProcessToken`/`TokenElevation` 检查当前令牌，未提权且未传 `--no-elevate` 时通过 `ShellExecuteExW("runas")` 重启自身并透传初始目录；用户确认后由新进程继续。用户点“否”时 `ShellExecuteExW` 失败，当前进程继续以普通权限打开主界面，不重复弹窗；扫描时跳过的目录数量显示在右下角，点“展开过程”可看明细。DLL 本身从不提权，避免库改变宿主安全上下文。

### Q11：为什么 UI 点“开始扫描”不闪了？

之前开始扫描会重置模型/整页状态导致整窗重绘。现在 `prepareScanUi` 保留已有结果表和统计，只更新状态 pill、当前文件、进度条等局部控件；文本先比较再 `setText`；样式属性真正变化才 `unpolish/polish`。同时 `scan_generation_` 防止旧任务排队的信号回来改写新状态。

### Q12：表头排序箭头和细竖线怎么实现的？Qt 原生指示器为什么隐藏？

`FileTableHeaderView` 继承 `QHeaderView` 重写 `paintSection`：每个列头都画上下两个三角箭头，位于文字右侧 8px；当前排序列对应方向用蓝色，另一方向/非排序列灰色；相邻列间画上下各缩进 10px 的细竖线。表体由 `FileItemDelegate` 在每列右缘补 `#EEF2F7` 线。`table_->setSortingEnabled(true)` 后再 `setSortIndicatorShown(false)` 只隐藏 Qt 自带指示器，点击表头仍由 QTableView 连接触发排序，`ui_model` 测试用 `QTest::mouseClick` 验证了升序/降序和指示方向。四列全部为 `QHeaderView::Interactive`，默认列宽之和超过视口，因此表格带横向滚动条且可拖拽列边界；测试通过鼠标按下-移动-释放验证列宽变化及 `horizontalScrollBar()->maximum() > 0`。界面不设置任何 tooltip（模型也不返回 `ToolTipRole`）。

### Q13：过程控制台如何保证不拖慢扫描？

控制台默认收起且不开启 `capture_log_`，DLL 的 `on_file` 回调直接返回，扫描关键路径没有逐文件日志开销。扫描过程中展开时启用采集：工作线程回调只加锁把 `{path,size}` 放入有上限（2048）的缓冲，`QTimer` 每 80ms 批量取出并按 120 行分页显示；实时记录最多 30000 条，超出时淘汰队首并在第一页提示已省略的数量。扫描结束后（无论过程中是否展开），首次展开进入最终模式：`consoleTotalLines()` 直接按结果表行数、超出提示和跳过项计算总行数，`renderConsolePage()` 每次只格式化当前页 120 行写入 `QPlainTextEdit`，末页包含跳过项明细与权限汇总；因此“不展开跑完后展开”内容完整，又避免了把 30000 行一次性塞进文本框导致卡顿。模型加载则直接借用 DLL 的 `FS_FileInfo` 指针，避免再复制一份 `FileEntry/wstring` 向量。DLL 通过静态链接 MinGW 运行库只依赖系统 DLL，便于交付。

### Q14：安全方面考虑了哪些点？

只读扫描；不跟随重解析点避免环路；路径统一处理长路径；C ABI 全缓冲截断并保证 `\0`；所有边界捕获异常；导出 CSV 对 `= + - @` 开头文本前置单引号防公式注入；提权路径作为单个参数传给 `ShellExecuteExW`，不经过 `cmd`；不联网、不落盘日志。异步排序/筛选只读内存快照，结果按代次回到主线程应用，不引入额外文件访问。

### Q15：1.1.0 的三项优化怎么讲？

- **目录批量入队**：子目录先在本地 `child_batch` 积累，满 64 个或目录结束一次性加锁入队并唤醒；目录任务只存扩展路径，扫描时还原展示路径，队列字符串内存约减半；完成判定仍靠 `pending_dirs` 为空且 `active_dirs == 0`。
- **大结果集排序/筛选异步化**：`FileFilterProxyModel` 改为继承 `QAbstractProxyModel`；≤4096 行同步，超过后复制轻量行快照到 `QThreadPool` 过滤并 `stable_sort`，每次查询递增代次、取消上一任务，旧结果回主线程后按代次丢弃；比较规则统一到 `FileTableModel::queryRowMatches/queryRowLessThan`。
- **控制台分页/按需渲染**：最终日志不再预构建 30000 条字符串，按页读取结果表并只格式化 120 行；实时日志用轻量记录并限制上限；页码条支持上一页/下一页，末页放跳过汇总。
- 数据：同轮基准宽树 1 线程 34.50 → 23.00 ms、2 线程 22.65 → 20.72 ms；1000 小目录 1 线程 440.15 → 392.78 ms；28 个自动化用例全部通过。

## 3. 现场可能写的极简代码片段

```cpp
// 队列排空判定核心（在 queue_mutex_ 下）
--active_dirs_;
if (pending_dirs_.empty() && active_dirs_ == 0) {
    work_drained_ = true;
    work_cv_.notify_all();
}
```

```cpp
// 批量发布进度：每 32 文件或目录结束调用一次
void ScanTask::flushWorkerProgress(size_t worker_index, WorkerResults& results) {
    WorkerProgress& slot = *worker_progress_[worker_index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.files += results.pending_files;
    slot.bytes += results.pending_bytes;
    slot.directories += results.pending_directories;
    slot.skipped_reparse += results.pending_skipped;
    if (results.has_current) {
        slot.current_file.assign(results.arena.data() + results.current_path_offset,
                                 results.current_path_length);
        slot.current_file_size = results.current_file_size;
        slot.last_file_tick = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        results.has_current = false;
    }
    results.pending_files = results.pending_bytes = 0;
    results.pending_directories = results.pending_skipped = 0;
}
```

## 4. 可以主动说明的不足

- 大量小目录多线程不升反降，这是文件系统层限制，已用原始 Win32 微基准验证，并在 SPEC 中改为不承诺线性加速。
- 目录队列无硬上限；百万级宽树可进一步做有界队列。
- MSVC 与 UAC 成功分支尚未自动化验证，列入后续 CI/改进方向。