# macOS Sparkle 自动更新失败：appcast→ZIP 同 host 连接复用 TLS -9816（2026-12-24）

## 现象

2.6.0 用户点「检查应用更新…」→ 找到 2.7.0 → 下载更新包时报「自动更新失败」。
`log show --predicate 'process == "VoiceStickApp"'` 的关键行：

```
15:56:40  CFNetwork Summary: appcast task success, connection=9, secure_connection_duration=3740ms
15:56:48  Connection 10: enabling TLS ... (20s 无响应)
15:57:08  Connection 10: failed to connect 3:-9816 ... reused=1 transaction_duration=20047ms
15:58:48  Sparkle: Error: A TLS error caused the secure connection to fail.
          URL https://dl.davenger.cloud/software/macos/v2.7.0/VoiceStick-2.7.0.zip
          NSURLErrorDomain -1200 (kCFStreamErrorDomainKey=3, _kCFStreamErrorCodeKey=-9816)
```

`-9816` = `errSSLClosedNoNotify`（server closed session with no notification），不是签名/包问题：
同一 ZIP 的 SHA-256 `ef3864de…f437` 与 18,284,547 字节和发布时一致，签名 `edSignature` 未变。

## 复现与根因

用本机 Swift + URLSession 复现（同一进程）：

1. `URLSession.shared.dataTask(appcast.xml)` → 200（约 1s）；
2. 紧接着用同一个 default 连接池下载 ZIP（`URLSession(configuration: .default)` 新建 session）→ **60s 不完成**；
3. 改用 `.ephemeral` session → 200，18,284,547 字节；或 ZIP 换到另一个 host（GitHub / COS 默认域名）→ 200。

结论：抓完 appcast 后，`dl.davenger.cloud` 的 HTTP/1.1 连接被服务端无通知关闭/失活，
Sparkle 下载 ZIP 复用同一 default 连接池的连接时卡 20s 后报 TLS -9816。
`Connection: close` 头或 `URLSession.shared.reset()` 实测均无效；同 host 同连接池是必要条件。
（Sparkle 2.9.1 的 `SPUDownloader` 没有可注入 URLSessionConfiguration / 每次改用 ephemeral 的官方入口，所以做的是服务端 URL 选择修复，不改 App 二进制。）

## 修复

- `scripts/update-appcast.py`：仅 **macOS ZIP 的 enclosure URL** 改用同桶的 COS 默认直出域名
  `https://voicestick-dl-1329978361.cos.ap-shanghai.myqcloud.com/software/macos/v2.7.0/VoiceStick-2.7.0.zip`；
  appcast 本身、Windows MSI、downloads.json 的 URL 都不动。
- 回归测试：`scripts/test_update_appcast.py::test_macos_zip_mirror_uses_alternate_cos_host`（确认 MSI 仍走 dl）。
- 实际投递：`deploy-website.yml` 新增「Sync appcast and downloads.json to COS」步骤，
  Pages 更新后把这两个小文件以 CI secrets 直传 COS（此前 COS appcast 只能由签名机人工转传）。
- run `51544983438` success：COS / Pages 两份 appcast 已一致（SHA-256 `a53b63d0…c2985`），
  都是 2.7.0 + 新 ZIP host，签名/长度未变。
- 修后复测：读 live appcast → URLSession 抓 appcast → 按 appcast 的 myqcloud ZIP URL 下载 →
  200 / 18,284,547 字节 / 13.1s，通过。

## 后续约束

以后改 `update-appcast.py --mirror-base https://dl.davenger.cloud` 时必须保持 macOS ZIP 走默认域名；
如果换 COS 自定义域名/桶，注意 `MACOS_ZIP_MIRROR_BASE` 常量要和同桶默认域名同步。
仅 Sparkle 下载受这个同 host 连接复用 bug 影响，Windows WinSparkle / 网页下载按钮不使用该连接池。
