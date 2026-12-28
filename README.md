# FolderScanner

Windows 目录扫描模块与 Qt Widgets 演示程序：输入根目录后在后台多线程递归枚举全部文件，实时回报当前文件、大小与汇总进度，可随时取消，结束后提供结构化结果。

## 特性

- **DLL 核心**：C ABI + header-only C++17 包装，跨 DLL 不传 STL 对象，不抛异常；MinGW 构建静态链接 `libgcc/libstdc++/libwinpthread`，DLL 仅依赖系统 `KERNEL32.dll` 与 `msvcrt.dll`。
- **并发与取消**：目录队列 + 工作线程池 + 独立进度线程；取消标志在枚举循环内检查；同进程可运行多个独立任务。
- **低开销数据结构**：路径写入每线程连续 `wchar_t` arena，记录为 32 字节 POD；目录任务只保存扩展路径，子目录每 64 个一批入队；结果默认零拷贝分桶，不排序；进度按 32 文件/目录边界批量发布。
- **可演进接口**：`struct_size` 版本化选项与回调、`fs_api_version()`、追加式函数（如 `fs_task_access_denied_count()`）。
- **完整界面**：单按钮开始/停止、可展开过程控制台（默认收起；按 120 行分页按需渲染，扫描完成后按结果表生成当前页与跳过项汇总，最多 30000 个文件行并明确提示超出部分）、保留旧结果的局部重绘、大结果集排序/筛选后台异步计算（≤4096 行同步）、筛选防抖 120ms、导出 CSV（256 KB 分块写入）、定位文件、DWM 融合标题栏、全列排序箭头与细竖线；去掉悬停提示；表格带横向滚动条，所有列可拖拽调宽；当前文件大小徽章与展开按钮固定宽度避免抖动。
- **提权与权限提示**：UI 启动时申请管理员权限；取消 UAC 则以普通权限继续运行；跳过项数量与原因仅在“展开过程”中显示，并区分普通权限与系统保护目录。
- **低内存结果模型**：核心结果零拷贝分桶；界面直接从 DLL 借用结果指针加载，跳过中间 `FileEntry`/`wstring` 向量；每行只保存一条完整路径与数值字段，文件名/目录按视图派生，筛选与排序使用 `QStringView` 不产生临时字符串。
- **质量保障**：28 个自动化用例（黑盒 14、白盒 8、UI 模型 6）、性能基准与内存指标、SPEC/设计/测试/性能/风险文档。

## 目录结构

```text
include/folder_scanner/   公共头：ScannerApi.h（C ABI）、Scanner.hpp（C++ 包装）
src/                      DLL 核心：PathUtils、ScanTask、ScannerApi
app/                      Qt Widgets 演示程序与启动提权工具
tests/                    黑盒、白盒、UI 模型测试与性能基准
docs/                     SPEC、设计、测试、性能、风险、决策、面试说明与截图
scripts/package.ps1       发布包与源码包生成脚本
```

## 构建（Windows + Qt 6）

已验证环境：Windows 11 x64、Qt 6.8.3（MinGW 13.1 64-bit）、CMake ≥ 3.21、Ninja、C++17。

```powershell
$env:PATH = "C:\Qt\6.8.3\mingw_64\bin;C:\Qt\Tools\mingw1310_64\bin;$env:PATH"
cmake -S . -B build-qt -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DFOLDER_SCANNER_BUILD_TESTS=ON -DFOLDER_SCANNER_BUILD_UI=ON `
  -DCMAKE_PREFIX_PATH="C:\Qt\6.8.3\mingw_64"
cmake --build build-qt
ctest --test-dir build-qt --output-on-failure
```

- 只构建 DLL 与测试：加 `-DFOLDER_SCANNER_BUILD_UI=OFF`，仅依赖 Win32 API 与 STL。
- Qt 的 MinGW 安装路径含空格时，GCC 可能无法定位自带头文件，可将工具链放到短路径后通过 `-DCMAKE_CXX_COMPILER=<短路径>/bin/g++.exe` 指定。
- 运行测试需能从 `PATH` 找到 Qt 运行库与 `Qt6Test.dll`；发布 UI 时执行 `windeployqt --release --compiler-runtime build-qt\bin\FolderScannerUi.exe`。
- MSVC 编译选项（`/W4 /permissive- /utf-8`）已在 CMake 中预设，但本交付的验证与数据均来自上述 MinGW 工具链。

## 运行 UI

```powershell
build-qt\bin\FolderScannerUi.exe                    # 启动时请求 UAC；取消后仍可普通权限运行
build-qt\bin\FolderScannerUi.exe "D:\data"          # 提权后直接扫描指定目录
build-qt\bin\FolderScannerUi.exe --no-elevate "D:\data"  # 跳过提权提示，便于自动化与截图
```

界面截图见 `docs/ui_*.png`：空闲、扫描中、取消、完成、展开过程控制台（含跳过项）。

## 调用示例

```cpp
#include "folder_scanner/Scanner.hpp"

folder_scanner::Scanner scanner(LR"(D:\data)");
scanner.setProgressHandler([](const folder_scanner::Progress& p) {
    // 在回调线程快速返回；UI 调用方自行投递到主线程。
});
scanner.setFileHandler([](const folder_scanner::FileEvent& event) {
    // 可选：逐文件回调，可能并发、乱序，适合日志/审计。
});
scanner.setFinishedHandler([](const folder_scanner::Summary& summary) {
    // 结束后读取 files() / warnings()。
});
if (scanner.start() != FS_OK) {
    return;
}
scanner.wait(FS_WAIT_INFINITE);
const auto files = scanner.files();
```

调用方可随时 `scanner.cancel()`；回调内只能调用 `cancel()` 与只读查询，不可调用 `wait()`/`destroy`。接口契约详见 `docs/SPEC.md`。

## 测试与性能摘要

- 自动化测试：`ctest` 3 个测试可执行文件、共 28 个用例全部通过（见 `docs/TESTING.md`）。
- 性能（16,000 文件 / 32 目录，热缓存，中位数）：同机多轮测量 1 线程 15.9–16.1 ms、2 线程 12.9–14.9 ms、4 线程 14.0–15.2 ms（优化前 18.9 / 15.4 / 18.1 ms）；排序路径 24.9–29.9 ms（优化前 32.0 ms）。
- 内存：核心 16k 文件 2 线程峰值工作集约 18–19 MB、私有提交约 12 MB；结果分桶零拷贝，取消合并副本；界面模型去掉重复路径与文件名/目录缓存。
- 目录形状限制：大量小目录受 NTFS/过滤驱动串行化影响，多线程可能慢于单线程，详见 `docs/PERFORMANCE.md`。

## 文档索引

| 文档 | 内容 |
| --- | --- |
| `CHANGELOG.md` | 版本更新日志、典型 Bug 复盘、踩坑与未完成事项（偏口语、好读） |
| `docs/SPEC.md` | 需求、ABI 契约、并发/内存/安全要求与验收清单 |
| `docs/ARCHITECTURE.md` | 模块职责、线程模型、关键代码含义与“为什么这样写” |
| `docs/TESTING.md` | 黑白盒/UI 用例清单、运行方式、覆盖边界与结果 |
| `docs/PERFORMANCE.md` | 基准方法、优化前后数据、内存分析与瓶颈解释 |
| `docs/RISKS_SECURITY.md` | 风险矩阵、安全设计与残余风险 |
| `docs/DECISIONS.md` | 关键取舍记录与改进方向 |
| `docs/INTERVIEW_QA.md` | 代码讲解提纲与面试问答准备 |
| `docs/SPEC.md` §10 | 开发规范 |

## 版本

`v0.1.0-spec` → `v0.2.0-core` → `v0.3.0-ui` → `v1.0.0` → `v1.0.1` → `v1.0.2` → `v1.0.3` → `v1.0.4` → `v1.1.0`；发布包由 `scripts/package.ps1` 生成到 `dist/`（已被 `.gitignore` 忽略）。

## 开源协议

本项目采用 [MIT License](LICENSE) 开源协议。