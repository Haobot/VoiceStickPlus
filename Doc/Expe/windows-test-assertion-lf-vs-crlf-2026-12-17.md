# Windows 测试断言写死 LF 必红：产品文本模式落盘转 CRLF、测试 binary 读保留 CRLF

- 日期：2026-12-17（Hy-ASR 默认引擎合入 main 后的 Windows 端验证）
- 相关文件：`desktop/windows/tests/core_tests_tencent.cc`（`TestTencentLegacyDefaultEngineMigration`）、`desktop/windows/tests/test_support.h`（`ReadTextFileForTest`）、`desktop/windows/src/app_config.cc`（`WriteTo`）
- 相关 commit：`f298e11b`（引入该测试的 Hy-ASR 合并）、`2fd4f84c`（测试侧修复）
- 同批验证的另一发现（配置污染）见 `Doc/Expe/wechat-click-toggle-acceptance-defects-2026-09-11.md` 追加节

## 症状

`voicestick_windows_tests` 在 `TestTencentLegacyDefaultEngineMigration`（`core_tests_tencent.cc:938`）断言红：

```
Assertion failed: migrated_text.find("config_version = 1\n") != std::string::npos,
file ...\core_tests_tencent.cc, line 938
```

macOS 上同一测试全绿，极易误判成「Windows 上配置迁移逻辑坏了」而去找 `IsLegacyTencentAsrDefault` 的岔路。

## 日志判据

- **值断言绿 + 文本断言红**：同函数内 `AppConfig::Load(temp).tencent_engine_model_type == "Hy-ASR"` 通过，红的全是比对文本内容的断言（`find("config_version = 1\n")`、`starts_with(...)`）⇒ 迁移逻辑是好的，红在断言。
- 失败后残留的 `%TEMP%\voicestick_tencent_engine_migrate_test.toml` **字节**是 `config_version = 1\r\n` + `tencent_engine_model_type = "Hy-ASR"\r\n` ⇒ 落盘内容正确，只是行尾 CRLF。
- 一句话判据：**「值断言绿 + 文本断言红 + 残留临时文件字节是 \r\n」= 断言行尾写死 LF，不是产品缺陷。**

## 根因

三个因素叠加，缺一不红：

1. **产品落盘走文本模式**：`AppConfig::WriteTo` 用 `std::ofstream`（默认文本模式）写 config.toml，Windows 文本模式把 `\n` 转成 `\r\n` —— 这是**既有行为、不是缺陷**（macOS 无此转换，落盘仍是 LF）。
2. **测试读取走 binary 模式**：`ReadTextFileForTest`（`test_support.h:938`）用 `std::ios::binary` 读，**保留 CRLF 不做转换**。
3. **断言写死 LF**：`find("config_version = 1\n")` / `starts_with("config_version = 1\n")` 只在 macOS（LF 落盘）成立。

于是 macOS 全绿、Windows 必红。迁移逻辑（`IsLegacyTencentAsrDefault` + 回写）两侧本就正确。

## 修复（2fd4f84c）：改测试，不改产品落盘行为

在 `TestTencentLegacyDefaultEngineMigration` 内加行尾归一化 lambda（去 `\r`），断言前先归一：

```cpp
const auto normalize_newlines = [](std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
};
```

**不动 `WriteTo` 的落盘行为**——文本模式转 CRLF 是 Windows 用户可读的既有形态，为让测试过而改成 binary 写会改变用户文件行尾，等于把测试问题变成产品回归面。

## 验证

- Windows 侧 CTest **2/2 全绿**（`voicestick_windows_tests` 143.98s、`voicestick_integration_tests` 98.42s）；11 个新增 tencent 测试逐一执行通过（单独跑测试 exe 退出码 0、末尾 `ALL TESTS DONE`、`Assertion failed` 计数 0）。
- **注意**：`2fd4f84c` 的镜像版修复由 macOS 侧提交，**未经 macOS 编译验证**（两测试文件均经 `key_spec.h` 链依赖 `<windows.h>`，clang 语法检查不可行），需 Windows CTest 复验。
- macOS 侧 `swift build`（App+Core 双 target）与 `VoiceStickTests` 2500/2500 全绿，不受影响（本次只动 Windows 测试文件）。

## 长期技术记忆

- **跨平台文本断言必须归一化行尾**：凡比对「落盘文本内容」的断言（`find`/`starts_with`/逐行比对），断言前去掉 `\r` 或按行拆分比较；写死 `\n` 的断言在 Windows 上是定时炸弹。
- **Windows 文本模式 `std::ofstream` 落盘 `\n`→`\r\n` 是既有行为**，不是 bug。测试读它要么 binary 读 + 归一化（可同时断言 BOM 等字节细节），要么文本模式读（但那样看不到现有字节形态）。本次选前者。
- **"改测试不改产品落盘"是正确取向**：产品行尾形态是用户可见的既有契约；为让测试过而改落盘行为会把测试问题变成产品回归。
- **macOS 全绿 ≠ Windows 全绿**：行尾、大小写、路径分隔符这类差异只在 Windows 暴露。Hy-ASR 合并前 macOS 2500/2500 全绿，仍漏掉这处红。
- **诊断顺序**：值断言红 ⇒ 怀疑逻辑；值断言绿 + 文本断言红 ⇒ 先去看文件**字节**（`xxd`/`Get-Content -Encoding Byte`），别急着改逻辑。

## 遗留/观察项

- `2fd4f84c` 镜像版修复待 Windows CTest 复验（macOS 侧无法编译验证）。
- 本次只改了 `TestTencentLegacyDefaultEngineMigration` 内 3 处断言；其他落盘文本断言是否也有写死 LF，新增此类断言时一律先归一化。
