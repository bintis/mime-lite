# 文件夹选择回归（独立 x64 / x86 PE）

## 范围与设计

`folder-selection.c` 使用实际 `CoCreateInstance` 创建 `CLSID_FileOpenDialog` /
`IID_IFileOpenDialog` 和 `IFileSaveDialog`，在 STA 中执行 `Show`，通过
`IOleWindow::GetWindow` 获取自身对话框。只链接已有 Win32 导入库，**不编译、链接或
mock `guest/comdlg32/filedlg.c`**，因此同一组 PE 可以比较旧版与新版 Mime。

控件 ID 取自该文件：Back=1001、Up=1002、Tree=1005、List=1006、Name=1008。
定时器在对话框线程内，通过真实列表的 `LVM_SETITEMSTATE` 产生选择通知，再发送
`NM_DBLCLK` 激活选中行；按钮使用 `BM_CLICK`，树使用 `TVM_SELECTITEM`。
每次发送窗口消息前检查 `GetWindowThreadProcessId == GetCurrentProcessId`。
无全局 `SendInput`、钩子、宿主输入、用户应用窗口或生产内部对象访问。

每例检查初始 `GetFolder`、导航后的精确文件系统目录、选择操作前提和 NameEdit 状态，
最后检查 `Show == S_OK`、`GetResult` 和
`IShellItem::GetDisplayName(SIGDN_FILESYSPATH)` 的**完整 UTF-16 路径逐字符相等**。
不能用“目录存在”或 basename 相同替代精确结果；重复目录例可以抓住静默返回更深层的问题。
NameEdit 不符仍会尝试接受，输出实际路径，而不是仅凭编辑框外观下结论。

## 12 个场景（每架构）

下表 `R` 是 PE 在自身所在目录下新建的唯一 `folder-fixture-PID-tick` 目录。
创建时不接管已有目录；正常结束（包括断言失败及已恢复的超时）只删除自己创建的文件与空目录。
fixture 有 `English/leaf`、`中文目录`、`repeat/repeat`、`manual` 和空文件 `draft.txt`。

| 场景 | 操作 | 最终精确结果（表内用 / 简写分隔符） |
| --- | --- | --- |
| double-English | 选中并双击英文目录 | `R/English` |
| double-Chinese | 选中并双击中文目录 | `R/中文目录` |
| same-name-child | 双击 repeat，其内部也存在 repeat | `R/repeat`，不能是 `R/repeat/repeat` |
| back | 进入 English，选择 leaf，再点 Back | `R` |
| up | 初始位于 English，选择 leaf，再点 Up | `R` |
| tree-parent | 进入 English，选择 leaf，通过树选择当前节点的父节点 | `R` |
| clear-selection | 选择 English 后清空列表选择，不手动清编辑框 | `R` |
| typed-relative-same-text | 选择 repeat，再在编辑框手输相同文本 repeat，双击原行 | `R/repeat/repeat`（此时更深层是用户显式输入） |
| typed-absolute | 选择 English，手输 R/manual 的绝对路径，再双击原行 | `R/manual` |
| initial-SetFileName | 显示前 SetFileName("manual") | `R/manual` |
| save-initial-across-folder | 普通 Save 初始 SetFileName("keep.txt")，再进入 English | `R/English/keep.txt` |
| save-selected-across-folder | 普通 Save 选择 draft.txt 填入文件名，再进入 English | `R/English/draft.txt` |

每个 PE 有 **12 次最终精确结果路径检查**；双架构合计 **24 次**，另有各例前提检查。
树节点缺失、控件 ID 不匹配、选择失败均报告 FAIL，不静默 SKIP。
旧逻辑预期前 7 例失败、后 5 例保护行为保持；这只是测试预期，不是旧版运行结果。

## 构建（默认且仅有的脚本行为）

按协调要求执行器保持 build-only，不提供 `--run` / `--mime`，也不调用其他 run.py。
它不启动任何 Mime/guest，不读取 VM、C 盘、用户应用或设置，不构建或部署 Mime。
它检查现有 CMakeCache 的源码目录必须是当前累计工作树，复用现有四个导入库。

```sh
python3 -I /home/wwt/Documents/Codex/2026-11-12/https-github-com-vexcited-mime/work/mime-source/tests/compat/run-folder-selection.py \
  --build /home/wwt/Documents/Codex/2026-11-12/https-github-com-vexcited-mime/work/mime-build \
  --output /home/wwt/Documents/Codex/2026-11-16/jx/work/round34/folder-tests
```

默认构建双架构，可用 `--arch x64` / `--arch x86`。核心命令与 tests/compat/run.py 一致：

```sh
clang --target=x86_64-pc-windows-msvc -std=c23 -ffreestanding \
  -fno-stack-protector -mno-stack-arg-probe -O1 -Wall -Wextra -Werror \
  -I "$SOURCE/guest/include" -I "$SOURCE/guest/rtl" \
  -c "$SOURCE/tests/compat/folder-selection.c" -o "$OUT/folder-selection-x64.obj"
lld-link /entry:mainCRTStartup /subsystem:console /nodefaultlib \
  /out:"$OUT/folder-selection-x64.exe" "$OUT/folder-selection-x64.obj" \
  "$BUILD/lib/x64/kernel32.lib" "$BUILD/lib/x64/user32.lib" \
  "$BUILD/lib/x64/ole32.lib" "$BUILD/lib/x64/shell32.lib"
```

x86 将 target 换成 `i686-pc-windows-msvc`，文件名及库目录换成 x86。
产物为两个 exe、两个 obj 和 `folder-selection-build.json`，后者记录实际命令、
源码/PE SHA256、PE Machine 和 `runtime_executed: false`。构建器检查 Machine 为
x64=0x8664、x86=0x14c；编译成功不代表运行通过。

## 执行、安全边界与计时

**本次测试作者只编译，未执行任何 Mime/guest。旧/新版对照由主代理负责。**
如果人工执行，必须先确认已有 VM 的实际 PID、二进制路径及 SHA256 与所用 mime 相同，
且它已经运行在原 C 盘。不要为测试启动、停止、重启、换版本或切盘；没有合格的现有 VM
就不运行。build 脚本不替代这项检查，也不自动运行下一条命令。

完成上述核对后，由操作人分别对两个架构执行，例如：

```sh
# MIME 必须是与当前已运行 VM 核对一致的二进制；不得盲目复制执行。
timeout --signal=INT --kill-after=5s 90s "$MIME" run "$OUT/folder-selection-x64.exe" > "$OUT/old-x64.log" 2>&1
```

新版使用独立日志名，不覆盖旧结果。仅在进程退出 0，12 个 CASE 全部 PASS，且最后有
`REGRESSION PASS folder-selection 12/12` 时判通过。失败日志含 expected/actual/HRESULT。

- 每例 5 秒软截止：独立线程只向自身 PID 的窗口投递 WM_CLOSE，包括自己的嵌套警告框。
- 软截止后仍卡住 1.5 秒：`TerminateProcess(GetCurrentProcess(), 124)`，不终止其他进程。
- 整个 PE 75 秒硬上限；宿主 SIGINT/控制台关闭也由自身 handler 终止本进程。
- 无子进程、无限输入循环、全局进程名 kill 或 VM 管理命令。
- 启用 FOS_DONTADDTORECENT、FOS_NOCHANGEDIR；不设置客户端 GUID、不改注册表/策略。
  Save 只检查返回路径，不保存用户文件。

## 局限

这是 Mime 控件 ABI 的 COM 集成回归，不是 Windows 原生对话框控件布局兼容测试。
双击用真实列表选择加对应通知模拟，不验证物理鼠标、焦点争用、宿主渲染或夸克本体。
不覆盖多选、取消后重用、UNC/长路径、网络盘或复杂输入法；用户程序、VM、设置均不操作。
普通断言失败/软超时会清理 fixture；进程级硬终止或断线可能留下这一小型独占目录用于诊断，
但不会留下测试自身窗口/进程。内核/整个 VM 不再调度时，guest watchdog 也不能运行；
宿主 timeout 不是 guest 已退出的证明，此时应如实记录，不自动关闭 VM。
