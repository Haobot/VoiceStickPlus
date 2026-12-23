# 语音「我要反馈」关键词唤醒

> 状态：**已实施**（Windows，2026-12-23）

托盘一级「我要反馈…」原有的手动入口之外，语音输入也可直接触发反馈草稿。

## 行为

- 录音转写按顺序出现「我 → 要 → 反 → 馈」四个字即命中；字间允许空白、中英文标点和少量语气词（啊/呀/吧/呢/嘛/哦/嗯/呃/哈等），不允许插入其他实词，避免把「我要求反馈」「我想反馈」误判为唤醒。
- 命中后**整段口述都当作反馈**：从原文中去掉四个唤醒字及紧邻的分隔标点，保留同一轮里的其余内容（唤醒词之前的铺垫和之后的正文都保留），不粘贴到前台应用、不写语音注入记录，也不受 `[voice_edit].enabled` 或输出目标限制。
- 去掉唤醒词后的原文交给现有 `llm_*` 配置（`LLMRefinementClient::SummarizeFeedback`）梳理成简洁、可直接提交的反馈正文；模型只做归纳，不补造事实，保留设备名、版本号、数字、错误码等术语。期间浮窗提示「正在梳理反馈…」。
- 摘要成功后预填到反馈对话框的多行输入框，由用户确认后手动提交；模型调用失败或返回空内容时回退到去掉唤醒词的原始口述，绝不丢内容。只说了唤醒词（无正文）则打开空输入框等待手输。
- 诊断上下文：`device_id` / 固件版本取当前语音会话的活跃设备；从托盘菜单手动打开时仍按原逻辑取首个已连接（否则首个已配对）设备。
- 反馈正文上限沿用对话框的 4000 个 UTF-16 码元；摘要/原文回退结果超长时在码点边界安全截断。

## 代码锚点

- `desktop/windows/src/feedback_wake.h/.cc`：`MatchFeedbackWake` 四字匹配与去唤醒词、`ChooseFeedbackDraft` 摘要/原文回退与裁剪（纯逻辑单测）。
- `VoiceStickCoordinator::HandleFeedbackWakeIfMatched`：在 `FinishWithFinalText` 与 finalizing watchdog 兜底路径中拦截；通过 `VoiceStickUi::ShowFeedbackDraft` 交给外壳。
- `LLMRefinementClient::SummarizeFeedback` / `BuildFeedbackSummaryPrompt`：复用现有 LLM 网络层与 `llm_*` 配置，专用反馈整理提示词。
- `Win32App::ShowFeedbackDraft`：异步梳理并回 UI 线程；`FeedbackDialog::Show(..., initial_content)` 支持预填草稿。

## 验证

- `build_win.bat` 构建通过。
- Windows CTest 2/2 全绿（`voicestick_windows_tests` + `voicestick_integration_tests`）。
- 单测覆盖：四字连续/标点空格/语气词/前后铺垫/重复唤醒词/仅唤醒词；近形负例（我要求反馈、我想反馈、我要反映、只要把问题反馈给我等）；摘要成功、失败回退原文、空摘要回退、4000 码元裁剪与 emoji 边界；协调器命中后不粘贴且 UI 收到去掉唤醒词的整段口述。
