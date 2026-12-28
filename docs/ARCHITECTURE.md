# 架构与代码讲解

本文说明模块边界、线程模型、关键实现选择与常见追问，供代码评审与面试讲解使用。需求契约以 `docs/SPEC.md` 为准。

## 1. 分层与职责

| 层 | 文件 | 职责 | 依赖 |
| --- | --- | --- | --- |
| 路径工具 | `src/PathUtils.h/.cpp` | 路径规范化（斜杠、`..`、末尾分隔符）、展示路径与 `\\?\` 扩展路径互转、根路径校验、Win32 错误映射与文本格式化 | Win32、STL |
| 扫描引擎 | `src/ScanTask.h/.cpp` | 单任务状态机、目录队列、工作线程池、进度上报线程、结果桶、告警与致命错误、排序索引 | Win32、STL、PathUtils |
| C ABI 门面 | `src/ScannerApi.cpp` | 不透明句柄 `FS_Task`、`struct_size` 兼容解析、异常兜底、缓冲区截断复制 | ScanTask |
| 公共接口 | `include/folder_scanner/ScannerApi.h` | 稳定 C ABI、状态/错误码、版本化结构体 | C 标准头 |
| C++ 包装 | `include/folder_scanner/Scanner.hpp` | RAII、回调到 `std::function` 的适配、结果拷贝、错误转换 | C ABI |
| 提权工具 | `app/Elevation.h/.cpp` | 判断当前令牌是否提权、参数转义、`ShellExecuteExW("runas")` 重启自身 | Qt Core、Win32 |
| 界面 | `app/MainWindow.*`、`FileTableModel.*`、`FileTableHeaderView.*`、`UiFormat.h` | 界面状态机、模型/过滤/排序代理、自绘表头与单元格竖线、过程控制台、CSV 导出、启动时提权调用 | Qt Widgets、C++ 包装 |

**高内聚低耦合的落点**：DLL 核心不依赖 Qt，可被任意 C/C++ 调用方复用；UI 只通过 `folder_scanner::Scanner` 使用 DLL，不接触内部类；路径规则集中在 `PathUtils`；提权逻辑独立于 `MainWindow`；表格绘制集中在自绘表头与委托。

## 2. 数据流

```text
调用线程                         DLL 内部
fs_task_start ──校验根目录──► 协调线程 coordinatorMain
                               ├─ 进度线程 progressLoop：每 33ms 聚合分片 → on_progress
                               └─ N 个工作线程 workerMain
                                     ├─ 取目录队列 DirectoryJob{extended, display}
                                     ├─ FindFirstFileExW 一次枚举
                                     ├─ 文件：追加线程私有 arena + 32B 记录
                                     ├─ 子目录：入队；重解析点：计数并跳过
                                     ├─ 每 32 个文件/每目录结束：flushWorkerProgress
                                     └─ 取消标志在每个条目检查
                               worker 全部退出 → finalizeResults（零拷贝；按需生成排序索引）
                               → 最后进度回调 → on_finished → 唤醒 wait()
调用线程 fs_task_get_file ──► 从 worker_results_ 桶读取（或 sorted_refs_ 索引）
```

## 3. 关键代码与原因

### 3.1 C ABI 与版本化（`ScannerApi.h`、`ScannerApi.cpp`）

- 所有导出函数用 `extern "C"` 与 `FS_CALL`，结构体首字段 `struct_size`；`parseOptions`/`parseCallbacks` 按声明大小逐字段读取，旧版调用方缺少 `on_file` 时按 `NULL` 处理。
- 原因：笔试要求接口可迭代。直接改结构体或跨 DLL 传 `std::wstring` 会导致 ABI 破坏与 CRT 混用问题；`struct_size` + 追加导出函数可以在 1.x 内演进。
- 异常边界：所有导出入口捕获异常并转错误码；工作线程与回调入口同样 `try/catch(...)`。回调抛异常不能穿透到扫描线程。
- 缓冲复制：`copyWideString` 始终截断、补 `\0`，并通过 `length` 输出真实长度，调用方可先传空缓冲探长度。

### 3.2 路径处理（`PathUtils`）

- 统一用 `GetFullPathNameW` 解析相对路径、斜杠与 `..`；展示路径去掉 `\\?\`，枚举路径统一加扩展前缀以绕过 `MAX_PATH`。
- 原因：Win32 长路径、UNC 与相对路径规则不统一；把差异收敛在一处，扫描线程只接受两种已规范化的路径。

### 3.3 线程模型与取消（`ScanTask.cpp`）

- **为什么不用 `std::async`/future 递归**：每个目录一个 future 会产生大量堆分配和递归栈；目录队列让线程数固定，子目录只是队列项。
- **为什么独立进度线程**：工作线程只更新计数与最近文件；上报线程负责按间隔聚合和调用用户回调，避免调用方慢导致枚举抖动（回调应快速返回，UI 通过 Qt 队列信号转移到主线程）。
- **取消**：`cancel_requested_` 是原子标志；`cancel()` 修改标志后短暂获取 `queue_mutex_` 再 `notify_all`，避免“检查谓词与进入等待之间丢唤醒”。工作线程在每条 `FindNextFileW` 前检查；`coordinatorMain` 等待全部 worker 退出，因此 `wait()` 返回时不再有访问任务的内部线程。
- **队列排空判定**：仅当 `pending_dirs_` 为空且 `active_dirs_ == 0` 时置 `work_drained_`。如果只看队列为空，最后一个正在扫描的目录尚未把子目录入队时会误判完成并退出。
- **析构**：`~ScanTask()` 等价于 `cancel()` + `wait(INFINITE)`；`wait()` 在 `wait_mutex_` 持有下 `join` 协调线程，多个等待者不会重复 join。

### 3.4 内存与性能（核心改动）

1. **32 字节 POD 记录 + 分桶 arena**：`FileRecord` 保存偏移/长度/属性/大小/时间；路径只追加一次到工作线程私有 `std::vector<wchar_t>`。原因：逐文件 `std::wstring` 会造成 N 次堆分配与分配器竞争；一轮 `FindFirstFileExW` 已同时给出大小与时间，无需再 `stat`。
2. **进度批量发布（每 32 文件或目录结束）**：工作线程在 `WorkerResults` 中累计 `pending_*` 与最近文件的 arena 偏移；`flushWorkerProgress` 才加一次分片锁并复制最近路径。原因：此前每个文件都要锁 `WorkerProgress`、拷贝 `wstring`、读取时钟，是 16k 文件级负载的固定开销；改为批处理后，路径仅在 flush 时从 arena 拷贝，且 `last_file_tick` 只在 flush 时取时钟。若取消发生，`workerMain` 在目录返回后仍 flush，保证汇总计数完整。
3. **结果零拷贝分桶**：取消原先的“把各线程 arena/records 全量复制到任务级 arena”步骤。未排序时，结果就保留在各线程桶里，`fileAt(index)` 顺序定位桶；`FS_FLAG_SORT_RESULTS` 仅额外生成 `SortedRef{bucket,index}`（8 字节/文件）并排序引用，不复制路径。收益：扫描结束不再出现“最终结果 + 所有源桶”约 2 倍峰值，同时省去合并拷贝耗时（16k 文件基准排序路径约降 22%）。借用路径指针在任务销毁前保持有效，桶在任务生命周期内不移动。
4. **可复用枚举模式缓冲**：`WorkerResults::find_pattern` 在目录之间复用 `std::wstring` 容量，避免每个目录重新分配 `path\*`。
5. **默认不排序**：`FS_FLAG_SORT_RESULTS` 才排序；UI 把排序交给异步代理模型，避免核心关键路径 O(N log N)（`CompareStringOrdinal` 比较器）。
6. **自动线程数 `clamp(hw, 2, 4)`**：宽树负载 2 线程最优；更多线程在大量小目录或系统目录上因 NTFS 元数据锁/过滤驱动反而变慢。调用方可用 `thread_count` 显式覆盖。
7. **进度轮询小缓冲 & 单趟聚合**：`Scanner::progress()` 先用 512 字符栈缓冲调用 C ABI，超长路径才分配堆内存；`collectProgress()` 在一趟加锁遍历中同时完成计数聚合与最近文件拷贝，避免对最新分片二次加锁。
8. **界面直接加载结果**：新增 `Scanner::fileInfoAt()`，`FileTableModel::setEntriesFromScanner()` 直接从 DLL 借用 `FS_FileInfo` 指针生成行，省掉 `std::vector<FileEntry>` 与全部 `wstring` 路径副本；导入后立即销毁任务释放核心桶。
9. **DLL 独立运行时**：CMake 对 MinGW 的 `FolderScanner` 目标使用 `-static -static-libgcc -static-libstdc++`，导入表只保留 `KERNEL32.dll`、`msvcrt.dll`；宿主程序无需额外 MinGW 运行库，Qt UI 自身仍由 `windeployqt` 打包运行时。
10. **交互侧优化**：筛选防抖 120ms、CSV 256KB 分块写入、列宽拖拽、无 tooltip、控制台按页按需渲染（默认收起不承担逐文件日志存储）。
11. **目录批量入队（v1.1.0）**：工作线程在枚举目录时把子目录先攒进本地 `child_batch`，达到 64 个或目录结束时一次性加锁写入 `pending_dirs_`（单条 `notify_one`，多条 `notify_all`）；队列任务只保存扩展路径，扫描时用 `PathUtils::toDisplayPath` 还原展示路径，较原先双路径存储减少约一半队列字符串内存。`active_dirs_` 仍在该批入队之后才减一，完成判定条件不变；取消时丢弃未入队批次。
12. **结果桶预分配**：任务启动时为每个工作线程的 `records` 与 `arena` 预留小容量（1024 条 / 64KB），降低大目录扫描前几次扩容拷贝；空目录场景的固定内存开销可忽略。

### 3.5 告警与无权限目录

- 子目录枚举失败（如 `ERROR_ACCESS_DENIED`）不终止任务：`error_count_` 计数、`access_denied_count_` 单独计数（不受 200 条明细上限影响），明细最多保留 200 条路径+错误文本。根目录枚举失败才升级为 `FAILED`。
- **UI 提权与启动激活**：`main.cpp` 在创建主窗口前检查 `TokenElevation`；未提权且没有传 `--no-elevate` 时，用 `ShellExecuteExW("runas")` 重启自身并透传初始目录，调用前执行 `AllowSetForegroundWindow(ASFW_ANY)` 允许提权后的新进程抢占前台。用户取消 UAC（`ShellExecuteExW` 失败）时继续以普通权限显示主窗口。`showEvent` 首次触发时安排 `ensureForegroundActivated()`：`raise/activateWindow` 后若 Win32 `GetForegroundWindow` 仍不是本窗口，则短暂切换 `HWND_TOPMOST`→`HWND_NOTOPMOST`、`BringWindowToTop`、`SetForegroundWindow/SetActiveWindow`，并在 150ms 后若仍未激活再重试一次，解决“窗口在前台但未激活/键盘无焦点”的问题。窗口标题为 `FolderScanner`。此时无权限目录被跳过，页脚保持简洁，跳过项数量与明细只在“展开过程”中显示。提权只发生在 UI 进程，DLL 自身从不请求权限，避免库悄悄改变宿主权限。
- 参数转义：`quoteArgument` 给路径加双引号，路径以反斜杠结尾时再补一个反斜杠，防止 `"C:\"` 把结束引号转义掉；路径作为单个参数传给 `ShellExecuteExW`，不经过 `cmd`。

### 3.6 Qt 界面结构

- **模型层**：`FileTableModel` 每行只保存一条 `QString fullPath`、分隔符位置、大小/时间/属性与数值 `modifiedMs`；`fileName` 与 `directory` 通过 `QStringView` 从完整路径按视图派生，大小/时间文本即时格式化（`UiFormat`）。扫描完成时调用 `setEntriesFromScanner()` 直接借用 DLL 结果的 `FS_FileInfo` 指针构造行（`Scanner::fileInfoAt`），不再先构造 `std::vector<FileEntry>` 复制全部 `wstring` 路径。`matches()` 直接搜索完整路径与格式化文本，`rowLessThan()` 用 `QStringView::compare` 比较并在同值时按完整路径与源行号稳定排序，排序/筛选不逐行分配临时 `QString`。筛选输入框使用 120ms 单次定时器防抖，避免每次按键全量过滤；导出 CSV 以 256 KB `QByteArray` 分块写入 `QSaveFile`，减少逐行小写入。
- **过滤/排序**：`FileFilterProxyModel` 是继承 `QAbstractProxyModel` 的自定义代理，不再依赖 `QSortFilterProxyModel` 的同步排序。源模型提供轻量行快照（路径、分隔符、大小、修改时间）；行数不超过 `kAsyncThreshold=4096` 时在 UI 线程同步计算，超过时交给 `QThreadPool` 后台执行过滤与 `std::stable_sort`，主线程只应用可见行索引与反向映射。每次查询递增代次并取消上一任务，旧任务完成后的结果按代次丢弃，界面在整理期间显示“正在整理 N 个文件…”。比较规则统一在 `FileTableModel::queryRowMatches/queryRowLessThan`，与源模型行顺序、同值按完整路径和行号兜底保持一致。
- **表头与单元格**：`FileTableHeaderView::paintSection` 自绘列头：固定高度、悬停底色、底边线、列间细竖线、紧跟文字右侧的上下双三角排序箭头（当前方向高亮）；`FileItemDelegate` 在每列右缘补细竖线。四列全部为 `QHeaderView::Interactive`，可拖拽列边界调整宽度；默认列宽之和大于视口，显示横向滚动条（`ScrollPerPixel`）。`setSortIndicatorShown(false)` 只隐藏 Qt 自带指示器，不影响 `setSortingEnabled(true)` 的点击排序（由 `ui_model` 测试用 `QTest::mouseClick` 验证升序/降序与指示方向，并用鼠标按下-移动-释放验证列宽拖拽）。
- **无悬停提示 & 防抖动**：模型不返回 `Qt::ToolTipRole`，代码中不调用 `setToolTip`，鼠标停留不会出现延迟信息框。当前文件卡片右上角的“展开过程”按钮与大小徽章各设固定宽度（96 / 92 逻辑像素），路径文本变化时按钮位置不来回跳动。
- **局部重绘**：`prepareScanUi` 在开始扫描时保留旧结果表和已有统计，只更新状态 pill、当前文件、进度条等局部控件；文本更新封装为 `setTextIfChanged`，样式状态变化才 `unpolish/polish`。原因：此前 `setEnabled`/重置模型联动导致整窗闪烁。
- **过程控制台**：默认收起（`process_console_->setVisible(false)`，按钮“展开过程 ▾”）。扫描进行中展开时启用 DLL 的 `on_file` 回调，工作线程写线程安全环形缓冲（上限 2048，溢出计数省略），`QTimer` 每 80ms 批量取出；实时日志存为轻量 `LiveConsoleRecord`（行号、大小、路径/文本），上限 30000 条，超出时淘汰队首并显示省略前缀。扫描结束后（完成、取消或失败）切换为最终模式：不预先生成数万条字符串，`consoleTotalLines()` 按结果表行数、超出提示、空行与跳过项计算总行数，`renderConsolePage()` 每次只格式化当前页 120 行写入 `QPlainTextEdit`；初始化与扫描结束时跳到末页，末页包含跳过项明细与权限汇总。控制台下方页码条提供上一页/下一页与“第 x / y 页 · 共 N 条”显示，按钮固定宽度避免抖动；收起时页码条隐藏。因此“不展开跑完后展开”内容完整，但任意时刻 `QPlainTextEdit` 中最多只有一页文本，翻页按需读取。
- **生命周期与代次**：`scan_generation_` 随每次扫描递增；进度/完成信号携带代次，旧任务已排队但晚到的信号被丢弃，避免快速重启时旧结果覆盖新界面。任务完成并取走 `files()` 后立即 `scanner_.reset()`，释放 DLL 侧结果桶与告警内存，只保留界面模型所需的字段。
- **标题栏**：`DwmSetWindowAttribute` 设置标题栏背景 `#F3F5F9`、深色文字、浅色边框与圆角；不再额外放置右上角技术标签。

## 4. 一次任务的内存形态

```text
ScanTask
├─ pending_dirs_        deque<DirectoryJob>：目录数 × extended（展示路径扫描时还原）
├─ worker_results_[N]   每线程：arena(wchar_t[]) + records(32B) + 一个复用 pattern
├─ worker_progress_[N]  每线程分片（64B 对齐）：计数 + 最近文件路径 + 时钟
├─ warnings_            ≤200 条文本
└─ sorted_refs_         仅 FS_FLAG_SORT_RESULTS：8B/文件，排序索引
```

结果内存与“文件数 × 平均路径长度 + 32B/记录”同阶；不保存文件内容，不持有打开的文件句柄（`FindFirstFileExW` 句柄在目录扫描结束即关闭）。

## 5. 扩展点

- **新增回调**：在 `FS_Callbacks` 尾部追加函数指针；历史调用方按 `struct_size` 自动取 `NULL`。
- **新增统计**：按 `fs_task_access_denied_count` 的模式追加 `fs_task_*` 查询函数，不改结构体布局。
- **新增扫描选项**：使用 `FS_Options::reserved` 或新增 `FS_FLAG_*` 位；未知位返回非法参数以保护负载。
- **UI 替换**：`Scanner` 与 `FileTableModel` 分离，前端可替换为表格视图、命令行监控或服务端适配。

## 6. 改进方向

1. **MSVC 正式构建与 CI**：当前 CMake 已写 MSVC 选项，但只在 MinGW 13.1 验证；补充 Visual Studio 2019/2022 的 CMakePresets 与 CI 矩阵。
2. **进度上报改为事件驱动**：当前线程每 33ms 轮询一次；文件很少时也会多等一个周期。可改为工作线程完成时 `notify`，同时保留节流，进一步降低尾延迟。
3. **超大目录队列控制**：`pending_dirs_` 无上限；百万级子目录的宽树可考虑有界队列 + 工作线程直接深度优先，减少排队内存与锁操作。
4. **取消粒度**：枚举巨型目录（单目录几十万文件）时仅按条目检查；可在 `FindNextFileW` 批内增加时间片检查，进一步缩短取消延迟。
5. **超大数据模型**：UI 排序/筛选已异步化，控制台已分页；百万行结果表本身仍可进一步改为虚拟滚动或分页取数。
6. **UAC 场景自动化**：UAC 安全桌面无法在普通自动化会话中点选，可增加基于模拟启动器的单元测试覆盖参数透传与失败回退。
7. **应用图标**：窗口/标题栏图标由代码绘制，尚未写入 `.rc` 资源作为 exe 文件图标，可用 `windres` 补上。