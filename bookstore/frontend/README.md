# 橄榄书房 Web

Vue 3 + TypeScript + Vite，使用同源 Django Session 与 CSRF。页面展示实际 API 内容、状态、权限与错误；没有离线 mock 数据或硬编码账号。

```sh
npm ci
npm run dev
# Vite 5173，将 /api 与 /media 代理至本机 8000
npm run build
# 产物：dist/，由 Django / WhiteNoise 或生产反向代理同源提供
```

需要 Node.js 20.19+ / 22.12+。已在 Node.js 24 下构建。后端 API 契约见 `../backend/API.md`。

## 入口

- `/`：公开书城、搜索与教会目录。
- `/church/:slug`：教会公开主页、受众权限过滤的栏目、自愿订阅。
- `/library`：本人订阅内容、订阅管理、实验设备 API 身份登记、一次性令牌与撤销。
- `/admin`：运营概览。
- `/admin/books`、`/admin/announcements`、`/admin/frames`：原稿/卡片、处理、预览、提交审核、审核发布和撤回。
- `/admin/tenants`、`/admin/members`、`/admin/accounts`：教会资料、同工角色和平台账号（按角色开放）。
- `/admin/jobs`、`/admin/audit`、`/admin/devices`：真实任务、审计和云设备能力边界。

Django 原生管理站是 `/system-admin/`，不能占用 Vue 的 `/admin` 深链。

## 交互与能力边界

请求默认 25 秒超时，上传 60 秒；CSRF 引导也有超时。写操作禁重复提交，失败保留表单；上传失败后复用已创建草稿 ID。管理查询、内容预览和个人数据使用代次检查或 AbortController，避免迟到结果覆盖其他空间/账号。工作台只在相应页面轮询，每 12 秒刷新，离开时清理定时器。

支持格式取自 `/api/v1/capabilities/`；基础格式 TXT/EPUB/EPB，PDF 依赖 Poppler，MOBI/AZW3 依赖可选 Calibre，HTML/OCR 未提供。相框计划首版对应内容开始/到期时间与文字/图片成品，不是设备播放引擎。当前 ESP32 固件没有云同步集成，设备页清楚标记为实验 API 身份，不伪造在线或实体交付状态。

这是响应式 Web 首版，不是已上线的微信小程序；无支付或自动续费模拟。浏览器表单和路由仅辅助权限，最终授权由后端逐资源执行。

## 浏览器测试选择器

登录/注册 `data-testid="auth-submit"`；管理侧栏 `nav-books`、`nav-announcements`、`nav-frames`、`nav-jobs`、`nav-members`、`nav-audit`、`nav-tenants`、`nav-accounts`；创建内容 `create-content`；保存 `save-content`；发布 `publish-content`；书籍 `book-card`；教会订阅 `subscribe-church`。表单均使用关联标签，支持通过用户名、密码、标题、权利人/来源等标签查找。
