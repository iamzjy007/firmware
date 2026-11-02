# 书城独立验收

本目录只包含测试、测试素材生成器和验证记录。测试不修改固件；设备 API 测试是模拟 HTTP 客户端，不代表现有硬件已连接云端。

## 目标覆盖

| 范围 | 正常路径 | 异常与隔离路径 |
|---|---|---|
| 账户 | 注册、登录、退出、会话恢复 | CSRF、错误密码限速、未登录写入、错误输入 |
| 租户 | owner/editor/reviewer 工作流 | 跨租户读取/编辑/发布、普通订阅者提权 |
| 发布 | 草稿、审核/发布、定时与过期、撤回 | 公开查询不得泄漏草稿；撤回/到期后下载与 manifest 同步失效 |
| 转换 | 小 TXT、EPUB、EPB 真实转换 | 坏文件、超大输入、ZIP 高压缩比/路径穿越、失败重试与 worker 恢复 |
| 相框 | 真实生成 1872×1404 baseline JPEG | 未授权下载、租户隔离、失败不发布成品 |
| 订阅 | 自愿订阅、取消订阅 | 取消不改变会籍；不得读他人订阅 |
| 设备 | 注册、带 token 获取清单、回执 | token 作用域、撤销、回执重放、错版本、跨设备/跨租户引用 |
| 浏览器 | 登录、进入租户后台、上传、任务进度、发布、个人订阅 | 空状态、失败提示、退出清除身份、页面无控制台错误 |
| 运维 | 存活/就绪检查 | 恢复过期运行任务、日志不返回原始凭据 |

## 执行约定

- Django 测试通过实际路由、认证、中间件、ORM 和转换代码运行；不得以复制实现逻辑或仅 schema 检查代替。
- 浏览器测试使用真实 Django＋Vue 服务和 Chromium。CLI 浏览器在受限环境需要本地 socket 权限；失败应报告环境错误，不能记为应用通过。
- 所有测试账户、租户和设备 token 都是临时生成，仅用于隔离测试数据库。不要将真实部署账户密码写入代码或报告。
- 本目录的最终验证报告需明确测试数量、命令、成功/失败、外部阻塞与尚未接入的能力，不能把 SQLite 试点验收当作量产容量或商业合规结论。

## 已验证命令

从 `bookstore/` 目录运行（将 Python 路径替换成自己的虚拟环境）：

```bash
DJANGO_DEBUG=1 PYTHONPATH="$PWD" /workspace/.setup/bookstore-venv/bin/python backend/manage.py test qa -v 2
```

真实浏览器需要独立本机测试数据库与已构建的前端，先迁移、启动仅本机服务，再运行：

```bash
DJANGO_DEBUG=1 BOOKSTORE_DATA_DIR=/workspace/.setup/bookstore-browser-data /workspace/.setup/bookstore-venv/bin/python backend/manage.py migrate --noinput
# 在独立终端启动 QA 服务；这个 DEBUG 配置仅用于本机验收。
DJANGO_DEBUG=1 BOOKSTORE_DATA_DIR=/workspace/.setup/bookstore-browser-data /workspace/.setup/bookstore-venv/bin/gunicorn --chdir backend config.wsgi:application --bind 127.0.0.1:8000 --workers 1 --timeout 120
PYTHONPATH="$PWD" /workspace/.setup/bookstore-qa-venv/bin/python qa/browser_smoke.py --data-dir /workspace/.setup/bookstore-browser-data
```

`browser_smoke.py` 只接受 localhost，默认在结束时清除本轮生成的临时账号/租户/内容。管理员截图遮蔽账号标识，报告不保存密码或设备 token。故障场景只注入单次 503/上传连接中断，其他数据来自真实后端；迟到响应来自实际已授权请求，延后交付后验证关闭/退出隔离。

本执行器的 Chromium 网络子进程受到本地 socket 限制，验收使用单进程 Chromium，并明确阻止外部 URL。它仍运行实际 Vue JavaScript、会话 cookie、上传与下载 HTTP；不是静态 HTML 或模拟 DOM 验收。执行器要求本地 socket 权限时，需通过其受支持的运行审批；不要关闭远程 TLS 或绕过网络策略。

最终结果见 [VALIDATION.md](VALIDATION.md) 和 [validation-summary.json](validation-summary.json)。`artifacts/` 为本机实际截图与原始浏览器报告，默认不纳入 Git。
