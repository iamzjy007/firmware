# 书城 MVP 独立验证记录

验证日期：2026-11-02。范围：本次 Django＋Vue＋SQLite 试点实现；本记录不是服务器上线证明、正式微信小程序验收或 ESP32 真机认证。

## 结论

独立 QA 执行的 **26 项 API 集成测试全部通过**，最终运行耗时 **7.146 秒**；真实 Chromium **11 个端到端步骤全部通过**。浏览器使用实际构建的 Vue 页面、Django/Gunicorn 服务、数据库、转换 worker、会话和文件下载，没有将预制页面或虚构成功响应作为闭环证据。

故障测试显式注入一次列表 503 和一次上传连接中断；迟到预览测试先取得真实、已授权的服务端响应，再延后交付。其他业务数据和响应来自实际后端。

转换与运维专项由相应开发代理独立执行，来源和范围在后文单列，不计入上述 26 项 QA 测试数。

## 验证环境与边界

- Python 3.12、Django 5.2.18、DRF 3.17.2；SQLite 隔离测试数据库；每个 API 用例使用临时私有媒体目录。
- API 测试经生产 URL、认证、中间件、ORM、worker 与转换子进程运行。权限检查使用 Django session cookie，没有使用 DRF `force_authenticate` 绕过认证。关键下载还通过真实 CSRF/login 端点建立会话。
- API fixture 的密码哈希使用测试专用 MD5 加速，这不代表生产密码配置；独立浏览器服务使用应用正常密码配置，完成实际注册和密码校验。
- 浏览器：Chromium `154.0.8037.57`、Playwright 1.62.0；Gunicorn 23.0.0；已构建的 Vue 静态资源通过同一个 Django/WhiteNoise 服务加载。
- 页面视口 1440×1050，并检查 1365×768 后台侧栏。小尺寸侧栏导航底部 623、页脚底部 743，均在 768 高度内，无重叠或截断。
- 本执行器限制 Chromium 网络子进程的 socket。最终使用单进程 Chromium、本机直连，并阻断全部外部 URL；页面自身仍发送真实 HTTP、cookie 和文件请求。未关闭远程 TLS 校验，未修改网络策略。
- 本地浏览器服务使用专属测试数据目录和 DEBUG/HTTP 配置，不与预览部署数据混用；此配置不得直接用于公网生产。
- 验收账户、教会和资料均为临时自创 QA fixture。截图中的资料明确标注验收；管理员截图遮蔽账号标识，不包含密码、token 或真实用户信息。

## API 集成结果：26/26

命令（从 `bookstore/` 执行）：

```bash
DJANGO_DEBUG=1 PYTHONPATH="$PWD" /workspace/.setup/bookstore-venv/bin/python backend/manage.py test qa -v 2
```

最终输出为 `Ran 26 tests in 7.146s / OK`，无跳过。原始执行日志位于 `/tmp/bookstore-qa-api-final.log`；机器摘要见 [validation-summary.json](validation-summary.json)。

| 领域 | 已实际验证 |
|---|---|
| 会话与 CSRF | 注册/登录/退出、CSRF 缺失拒绝、登录轮换后仍可用、有效 token 的跨站写入仍拒绝 |
| 防滥用与异常输入 | 错误密码限速；顶层数组/null/string、超深 JSON、超限 JSON；畸形字段、ID、UUID、digest、超长 bearer 均为 4xx，不是 500 |
| 租户与角色 | 跨租户草稿不可见/不可改/不可发布；editor 无发布和自提权权限；最后 owner 不可删除；匿名不能建内容/教会/平台账号 |
| 发布生命周期 | 实际提交、审核、发布；未来发布时间和到期内容对公众不可见；发布后不可静默修改；撤回后不可继续下载 |
| 字段级隐私 | public、普通用户、成员、其他租户同工均看不到内部审核备注、授权声明原文、source_url、warnings 和任意内部 metadata；本租户 manager 保留必要完整字段 |
| 订阅 | 自愿订阅/取消；与 Membership 分离；不能读或删除他人的订阅 |
| 真实内容成品 | TXT、EPUB、已生成 EPB 的实际 worker 转换/校验；传输整文件 SHA-256 正确，package hash 与 file hash 分离；损坏 EPB 不会仅改扩展名放行 |
| 资源与失败 | 超限上传无作业；坏 ZIP、高压缩比 ZIP、路径穿越拒绝；失败可重试/修正原稿后成功；排队取消；过期 running 作业可恢复 |
| 相框 | 真实生成 1872×1404 baseline JPEG；公开、跨租户拒绝受限图，实际成员会话可下载 |
| 设备实验 API | token 哈希保存、只返回一次、owner 隔离、轮换撤销；设备 token 不授予后台权限；需要订阅及兼容 profile 的清单与下载 |
| 回执和清单失效 | event 幂等不增行；变更复用 event_id 冲突；错 hash、跨设备、超期新事件拒绝；取消订阅、撤回、manifest 过期后不得据此新下载 |
| 健康 | 实际数据库 readiness；健康响应无凭据字段 |

**回执合同的明确选择：** 本次采用 MVP 严格 current-grant。过期 manifest 不接收新的回执事件；已接收的相同 event/payload 即使过期仍幂等成功，变更 payload 返回冲突。未来若实现离线迟到历史上报，应单列历史窗口、late 标记和统计语义；本次不将其记作已提供能力。

## 真实浏览器结果：11/11

准备独立数据库并启动本地服务后运行：

```bash
PYTHONPATH="$PWD" /workspace/.setup/bookstore-qa-venv/bin/python qa/browser_smoke.py \
  --data-dir /workspace/.setup/bookstore-browser-data
```

本轮开始于 `2026-11-02T09:05:47.462851Z`，结束于 `2026-11-02T09:06:27.363457Z`，全部步骤通过；无未捕获页面异常、无实际后端 5xx。故障注入的单次 503 独立标记，不混入实际服务异常统计。

1. 真实注册普通账户；进入后台明确拒绝管理权限。
2. 错误密码给出可恢复错误，之后正确登录成功。
3. 直接进入及刷新 `/admin/books` 返回 Vue 工作台，未被内置 Django admin 路由截获。
4. UI 上传自创中文 TXT，真实 worker 转换，再通过按钮提交、审核、发布。
5. UI 创建并审核发布自创教会公告。
6. 列表请求遭遇一次 503 后显示明确错误；点击重试恢复既有内容。
7. 草稿已创建但上传连接中断时，表单和文件保留；重试复用原内容 ID，不生成重复草稿，真实上传及处理完成。
8. 普通 reader 自愿订阅后，在个人书库看到书籍，并通过浏览器实际下载；整文件 SHA-256 与成品元数据匹配。
9. 延后真实预览响应，关闭预览并退出后再交付，旧内容不会重新出现。
10. 在设备 API 页面不填写可选序列号即可登记实验云身份；一次性 token 关闭后隐藏，撤销后条目消失。
11. 取消教会订阅后，书库条目消失；退出后身份清除。

实际截图：

- [用户书城，可 Git 保留](previews/storefront.png)（[本机原始截图](artifacts/storefront.png)）
- [管理工作台，可 Git 保留](previews/admin-workspace.png)（[本机原始截图](artifacts/admin-workspace.png)）
- [1365×768 后台](artifacts/admin-1365x768.png)
- [浏览器原始记录](artifacts/browser-result.json)

这些文件来自当前通过的运行，重跑前会清除旧截图；`previews/` 两张图共约 0.4 MB，可随 Git 保留。`artifacts/` 默认忽略 Git，当前执行工作区可预览。可提交的机器摘要仅保存步骤、版本、哈希和结论，不保存账户或凭据。

## 专项证据与责任来源

- **Pipeline 专项：45 tests，29.501 秒，OK，无 skip。** pipeline 代理在最终代码上运行：

  ```bash
  /workspace/.setup/bookstore-venv/bin/python -m unittest discover \
    -s /workspace/firmware/bookstore/pipeline_tests -p 'test_*.py' -v
  ```

  QA 已直接核对最终日志 `/workspace/.setup/bookstore-pipeline-validation-final.log` 的测试数与 OK。该专项包含资源限制、转换/帧、深色主题与副标题真实像素/hash、worker 参数传递、任务取消恢复、产物配额与保留规则，细节以测试实现为准。它是 peer 执行证据，不重复算作本 QA 独立的 API 测试。

- **运维专项：8 项配置/备份/恢复测试。** 由 runtime 代理执行；命令为 `python3 -m unittest discover -s bookstore/deploy/tests -v`，包括真实 SQLite/WAL＋media 归档恢复、校验、恶意路径/链接拒绝、拒覆盖及独立 vhost；结果在机器摘要中标注 peer 来源。容器构建、SQLite 备份、压缩包安全、源文件一致性和公开域名状态由部署负责人另行出具证据，本记录不把本机测试替代外部上线验收。

- **固件兼容检查与 seed_demo 自测：** root 代理提供真实 EPB 产物调用生产 reader C 的 4 个 fixture，以及隔离 seed_demo 重跑/撤回保留验证。此类 host C 兼容检查更强于仅 writer/verifier 自验证，但仍不是 ESP32 真机测试。

## 本轮发现并关闭的关键差异

- 畸形 membership ID 曾进入 ORM 引发 500，现路由约束后返回 4xx，并有回归覆盖。
- 成品下载不得丢失实际 session 认证；未发布 manager 与已订阅用户的真实 cookie 下载已独立通过。
- 内部工作流字段公开泄漏由 root 审查提出，字段级权限补修后已通过独立 marker 验证。
- 过期 manifest 回执采用上述产品合同；不是为了测试而把合理离线历史能力误称为漏洞。
- 桌面小高度侧栏页脚曾截断；nav 滚动与固定页脚补修后，1365×768 实际几何与截图通过。
- 页面首次并发加载的旧请求、上传后弹窗从“创建”变“编辑”、异步退出确认属于需正确处理的 UI/测试时序；最终场景使用稳定定位与真实完成确认，未依赖任意睡眠伪造通过。

## 尚未证明或本版明确未提供

- 本记录不证明 `book.zjy7.top` 已公开部署、域名/TLS/服务器防火墙/备份恢复已在远端全部通过。最终外部部署状态以 root/runtime 交付为准。
- 现有 ESP32 固件没有因为云端发布而自动接入云 manifest、相框下发或回执；设备接口测试是 HTTP 模拟客户端，尚无硬件实测。
- 微信正式小程序的域名、证书、手机授权、后台行为和真机互操作未在本次浏览器验收中验证。
- 付费/支付、OCR、DRM 内容、MOBI/AZW3 可选能力、完整 EPUB 排版、长期离线历史回执不列为已实现。
- 这些测试不代替长时商业容量、真实移动设备浏览器矩阵、售后恢复演练或独立安全审计。SQLite 试点结果不外推为大规模多 worker 写入能力。
