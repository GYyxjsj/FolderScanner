# 测试报告

## 1. 运行方式

```powershell
# 需保证 PATH 中可找到 Qt 6.8.3 / MinGW 13.1 运行库与 Qt6Test.dll
ctest --test-dir build-qt --output-on-failure
# 或直接运行：
build-qt\bin\FolderScannerTests.exe
build-qt\bin\FolderScannerWhiteBoxTests.exe
build-qt\bin\FolderScannerUiTests.exe
```

最近一次执行结果（Release，Windows 11 25H2，x64）：

```text
1/3 Test #1: black_box ........................   Passed    1.64 sec
2/3 Test #2: white_box ........................   Passed    0.02 sec
3/3 Test #3: ui_model .........................   Passed    0.47 sec
100% tests passed, 0 tests failed out of 3
```

共 26 个用例：黑盒 14、白盒 7、UI 模型 5。测试框架为工程内轻量 `TestHarness.h`（宏断言 + 用例注册），不引入 GoogleTest 等第三方库。

## 2. 黑盒测试（`tests/scanner_tests.cpp`，链接 `FolderScanner.dll`）

| 用例 | 验证点 |
| --- | --- |
| `api_version_and_argument_validation` | `fs_api_version()`；空/非法参数与非法 flags；`struct_size` 版本化的 `FS_Options` 与旧版 5 字段 `FS_Callbacks` 兼容；空句柄函数安全 |
| `recursive_scan_with_cpp_wrapper` | 递归统计、隐藏/普通文件、`on_file` 逐文件事件数量与结果一致、进度回调串行且完成后不再触发、最终进度等于汇总、轮询 `progress()` 与回调一致、回调内取消/查询 |
| `empty_directory_completes` | 空目录正常完成，目录计数含根目录，文件数为 0 |
| `relative_path_and_separator_normalization` | 相对路径、`/` 与 `\` 混用、末尾分隔符、`..` 规范化 |
| `long_path_beyond_max_path` | 超过 `MAX_PATH` 的深层路径可扫描并返回完整展示路径（无 `\\?\` 前缀） |
| `junction_is_not_followed` | 目录联接不展开、计入 `skipped_reparse_points`、不重复计数目标文件 |
| `cancel_from_progress_callback` | 进度回调内调用取消；返回 `CANCELLED`；保留已收集的部分结果；最后一次进度为终态 |
| `cancel_immediately_from_caller` | `start` 后立即取消能快速结束；析构不阻塞 |
| `destructor_cancels_running_task` | 运行中销毁对象等价于取消并等待完成，无悬挂线程 |
| `concurrent_tasks_are_independent` | 同一进程内两个任务并行运行，结果、告警与状态互不干扰 |
| `invalid_root_paths_fail_synchronously` | 不存在/非目录/非法名称/超长路径同步失败，状态直接 `FAILED`，`wait` 返回 `FS_OK` |
| `c_api_manual_scan_and_buffer_truncation` | C ABI 手工调用流程；进度/告警缓冲区截断与真实长度、空缓冲探长；越界索引；NULL 参数 |
| `sorted_results_and_zero_copy_result_access` | `FS_FLAG_SORT_RESULTS` 按不区分大小写路径排序；未排序 4 线程扫描 160 文件结果完整、无重复（零拷贝分桶索引正确）；`accessDeniedCount()` 初始为 0 |
| `access_denied_count_query_on_idle_task` | 新任务 `fs_task_access_denied_count()` 返回 0，空任务返回 0（已在参数校验用例覆盖） |

## 3. 白盒测试（`tests/whitebox_tests.cpp`，链接核心静态库）

| 用例 | 验证点 |
| --- | --- |
| `path_prefix_round_trip` | 驱动器/UNC 的展示路径 ↔ `\\?\` 扩展路径往返；已带前缀不重复添加 |
| `join_extended_handles_roots` | 根目录、普通目录、UNC 根、空根拼接子项 |
| `normalize_root_path_variants` | 混合分隔符、末尾 `/`、`..`、已扩展路径；拒绝空路径、设备路径、超长路径 |
| `win32_error_mapping_and_formatting` | Windows 错误码到 `FS_Result` 映射；错误文本无换行注入 |
| `task_configuration_clamps_values` | 自动线程数 `[2,4]`；显式线程上限 64、下限 1；默认进度间隔 33 ms；告警明细上限 200 |
| `task_state_machine_direct` | 直接构造 `ScanTask`：IDLE 下 `wait` 非法；失败路径同步终态；重复 `start`/`set_callbacks` 非法；未就绪时 `fileAt` 返回 `FS_ERR_NOT_READY` |
| `task_direct_scan_and_accessors` | 直接扫描单文件；进度、最近文件与大小、`fileAt` 边界、告警越界 |

## 4. UI 模型与工具测试（`tests/ui_tests.cpp`，链接 Qt6::Widgets + Qt6::Test）

| 用例 | 验证点 |
| --- | --- |
| `header_click_sorts_and_updates_indicator` | 用 `QTest::mouseClick` 点击自绘表头“大小”列：`QSortFilterProxyModel` 切换升序/降序、行顺序变化、`sortIndicatorSection/Order` 同步更新；默认列宽下 `horizontalScrollBar()->maximum() > 0`；鼠标按下-移动-释放列边界后列宽增大 |
| `filter_and_sort_roles` | 过滤大小写不敏感、匹配完整路径；清空过滤；按大小数值排序输出格式化文本；同名同大小记录按完整路径稳定排序；模型不返回 `ToolTipRole` |
| `elevation_helpers_are_safe` | `quoteArgument` 处理普通路径、空格与根目录结尾反斜杠；`isProcessElevated` 稳定返回布尔值 |
| `csv_fields_are_neutralized` | CSV 公式注入防护（`=`、`+` 前缀加单引号）；引号/逗号转义；普通中文文件名不变 |
| `model_loads_directly_from_scanner` | 扫描真实临时目录后调用 `setEntriesFromScanner()` 直接借用结果指针加载模型；行数、路径与大小总和正确（不经过中间 `FileEntry` 向量） |

## 5. 手工与界面自动化验证

使用 UI Automation（`InvokePattern`/`ValuePattern`）驱动真实窗口并截图，截图保存在 `docs/`：

| 场景 | 结果 | 截图 |
| --- | --- | --- |
| 空闲态 | 单按钮“开始扫描”、过程控制台默认收起、卡片只保留标题与数值、无右上角技术标签 | `ui_idle.png` |
| 扫描中 | 单按钮切换为“停止扫描”（红色描边）、实时统计/当前文件/当前大小、空状态提示“正在扫描”；页脚不显示跳过计数；展开按钮与大小徽章固定宽度（示例目录 `C:\Windows\System32`） | `ui_scanning.png` |
| 取消 | 单按钮恢复“开始扫描”、琥珀色状态与进度、保留已扫描部分结果；表格带横向滚动条（示例目录 `C:\Windows\WinSxS`） | `ui_cancelled.png` |
| 完成 | 中性演示树 `C:\ProgramData\FolderScannerDemo`：640 文件 / 65 目录 / 151 MB / 0.01 s；表格按名称稳定排序；所有列头双箭头在文字右侧；列间及表体细竖线；四列可拖拽调整宽度；横向滚动条可见；无 tooltip | `ui_completed.png` |
| 展开过程控制台（折叠后展开） | 默认收起完成扫描后再展开：演示树 `C:\ProgramData\FolderScannerDemo` 与 `C:\Windows\System32` 都可重建完整文件行、跳过明细与权限汇总；截图示例为 `--no-elevate` 扫描 `C:\Windows\System32\LogFiles`（含 2 条拒绝访问与汇总） | `ui_process_console.png` |
| 折叠扫描后展开完整性修复 | UIA 读取控制台 `ValuePattern`：演示目录（2,032 文件）2,032 行完整；System32 21,032 行完整且尾部包含跳过明细与汇总；超过 30,000 行时显示“其余 N 条见扫描结果表” | 自动化脚本验证 |
| 表格拖拽与横向滑条 | 列宽边界拖拽改变列宽；列宽总和超出视口时横向滚动条出现并可按像素滚动 | `ui_model` 自动化 + `ui_completed.png` |
| 取消悬停提示 | 移除全部 `setToolTip` 调用与模型 `ToolTipRole`，鼠标停留不再弹出延迟信息框 | 代码检查 + `ui_model` 断言 |
| 重扫保留旧表 | 开始扫描时只更新状态控件，不清空旧结果表、不整窗重绘（代码路径 `prepareScanUi` + 局部控件更新） | 扫描中重复操作手工核对 |
| 启动提权 | `main.cpp` 在创建主窗口前检查令牌；未提权且未传 `--no-elevate` 时调用 `ShellExecuteExW("runas")` 重启自身并透传路径；取消 UAC 后继续普通权限运行 | 手工核对；安全桌面无法自动化点选 |
| CSV 导出 | 导出列头、UTF-8 BOM、字段转义、公式字符中和 | 代码与 `csv_fields_are_neutralized` 覆盖 |

## 6. 性能回归

`FolderScannerBench` 输出中位数、最小值、吞吐、峰值工作集与私有提交；本次 16k 文件 / 32 目录 2 线程中位数 12.9 ms（优化前 15.4 ms），排序路径 1 线程 24.9 ms（优化前 32.0 ms）。完整数据与复现命令见 `docs/PERFORMANCE.md`。

## 7. 已知边界与未覆盖项

- UAC 安全桌面无法由自动化会话点击“是”；已通过 `--no-elevate` 覆盖普通权限分支、通过单元测试覆盖参数转义与提权查询，提权成功分支需人工双击验证。
- 访问拒绝计数在系统目录 `--no-elevate` 扫描中验证到 19 条告警与末行“共跳过 19 项（…当前为普通权限…）”；未创建依赖 ACL 的易碎单元测试（不同系统/用户权限差异大）。即使管理员提权，部分 Windows 目录（如 WMI 日志、恢复设置、打印队列等）仍由 ACL 仅授予 SYSTEM/TrustedInstaller 或服务账户，管理员仍会遇到拒绝访问；控制台会区分“普通权限”与“系统保护目录”两类原因。
- `WinSxS` 全量目录元数据量极大且受系统锁定/过滤驱动影响，未纳入基准；`C:\Windows\System32` 作为真实目录样本。
- 未在 MSVC 编译器上执行测试；只完成 MinGW 13.1 + Qt 6.8.3 验证。
- UI 截图与 UIA 脚本属于交付验证过程，不接入 CTest；接入 CTest 的 UI 测试为无窗口的模型/表头/格式化/提权辅助测试。