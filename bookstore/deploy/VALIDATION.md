# 本地部署验证记录

日期：2026-11-02。范围为本托管云中的本地 Docker；**不是阿里云主机实测，也不是已部署到 `book.zjy7.top`**。现有公网商城、远端 nginx、DNS、安全组和证书未被修改。

## 可交接镜像

| 项目 | 实际结果 |
|---|---|
| 镜像标签 | `epdiy-bookstore:pilot-20261102-final` |
| Image ID | `sha256:ab908932dd268a62accb4c4f93d1d9596504c390967e0b8cd976c6cb75c006c8` |
| 未压缩 image size | 300743777 B |
| 归档 | `/workspace/.setup/bookstore-pilot-20261102-final.tar.gz` |
| 归档长度 | 156512968 B |
| 归档 SHA-256 | `151e20c90a342b5eea1467a9311269f786bc3de90caeef60be1ea1a173750167` |
| 注册表 RepoDigests | 空；本轮没有推送镜像注册表，Image ID 不冒充 RepoDigest |

归档旁有同名 `.sha256`，权限均为 0600。归档导出自构建镜像，**不包含运行时配置、SQLite、用户 media 或管理员密码文件**。真正包含运行凭据的数据备份单独留在受限目录，不能加入公开交付物。此验证文档被 Dockerignore 排除，避免报告与镜像 ID 自引用。

本地两个业务容器保留运行：`epdiy-bookstore-web-1`、`epdiy-bookstore-worker-1`；应用仅监听 `127.0.0.1:18080`。此外曾启动两个仅本机端口的临时 nginx 用于模板验证，它们不是生产 Compose 的新增依赖。

## 实际执行结果

- Dockerfile 完成多阶段前端编译，pip 精确依赖安装、Poppler/Noto/libseccomp2 和真实 EPB 工具打包。运行源码归属 UID/GID 10001，两个业务容器均实际以 `10001:10001`、只读 rootfs 启动；data 可写。
- `deploy.sh up` 在首次实例完成真实 migrations、collectstatic、清理和就绪检查；后续完成 `0003_content_artifact_owner` 升级，并重复运行无额外迁移。
- 已存在 DB 的重复部署确实先生成一致备份再迁移。数据库存在性在容器 UID 命名空间内检测，避免主机不能遍历私有目录时被错误当作“无数据库”。
- `init-admin.sh` 使用私有文件注入随机测试凭据并成功创建平台账户；命令不输出密码。没有运行默认密码 demo 账户生成流程。
- 新版 `seed_demo --publish --wait-seconds 60` 通过真实现有 worker 产生 EPB/JPEG，明确发布 6 项自创示例；最终镜像再运行明确发布 0 项，保留既有数据与凭据。
- 真正执行 `backup.sh`，停止并恢复的只有本应用两个容器。SQLite/WAL 原始状态先复制到私有可写暂存，备份输入目录保持只读；归档经 `docker cp` 归给部署者，兼容本环境 UID 映射。
- 实际 seeded 归档恢复到新目录：SQLite `integrity_check=ok`，6 项发布内容与 2 个成功作业完整，3 个原稿/EPB/JPEG 文件与归档中的 SHA-256 逐一一致。恢复配置指向新目录和匹配镜像；原目录没有作为恢复输出被覆盖。
- 运维脚本宿主测试 **8 项通过**：真实 WAL 与 media 往返恢复、配置权限与拒绝覆盖、校验失败、路径穿越/链接拒绝、独立 nginx 渲染与 HTTPS 参数要求。命令：`python3 -m unittest discover -s bookstore/deploy/tests -v`。
- 临时 nginx HTTP 预览实测：HTML 首页 200、health 200、登录 POST 403、`/system-admin/` 403、私有 `/media/` 404；未使用 default_server。
- 临时 HTTPS 使用仅本地生成并显式信任的自签测试证书，保留证书校验；通过 CSRF 登录、鉴权 `me` 和 Secure session cookie 验证。**这不是已经申请的公网证书。**

主代理另行执行最终镜像源码比对（51 个实际运行文件 SHA 一致）及 24 次/4 并发只读 smoke；接口/浏览器/内容处理测试数量与结果见 [独立 QA 报告](../qa/VALIDATION.md)。这里不把其他 runner 或子场景重复累计为运维测试数。

## 最终镜像资源与真实相框渲染

复用已有自创 4000×3000 RGBA PNG（1200 万像素），通过本地 HTTPS 鉴权 API 设置 `theme=dark` 和非空中文 subtitle，再进入真实独立 worker；没有绕过任务队列或另外创建转换进程。结果保持未发布。

| 指标 | 最终镜像实测 |
|---|---|
| 子进程 RLIMIT_AS | 268435456 B（256 MiB） |
| worker cgroup memory.max | 402653184 B（384 MiB） |
| worker cgroup memory.peak | 195497984 B（约 186.44 MiB） |
| 作业状态 | succeeded，约 2.775 秒 |
| 成品 | 1872×1404、L 灰度、baseline JPEG，72697 B |
| 设备 profile | `ED103TC2-JPEG-GRAY-1872x1404` |
| 成品 SHA-256 | `8dba4481f10d6cb7c3c5f7c3a57f3bd00c70a300bb789cec26d9593209e4858e` |
| 深色文本面板像素 | `(64,64)=0`；外角为原图片灰度 119 |
| subtitle 带像素 | 5391 个亮像素、101279 个暗像素，证明文字实际绘制 |
| subtitle 带 SHA-256 | `def26ee7630d226ea85bd5ba048d76e0b35d209ccbb5f42d0abb5297dd5140bf` |

该 worker 峰值包含此容器自启动以来的作业、文件缓存和诊断开销，不能当作单个函数 RSS，也不能证明全部最大输入都能成功。原候选镜像上的 185.91 MiB 峰值只作历史对照，没有冒称为最终镜像结果。

随后一次 Docker working-set 样本为 web 58.38 MiB/256 MiB、worker 40.65 MiB/384 MiB。进程 RSS 样本：Gunicorn master 29812 KiB、Gunicorn worker 54492 KiB、转换 owner 54208 KiB；RSS 包含共享页，不能相加当作物理内存用量。它们不是阿里云容量或长稳结论。

原始本地证据：

- `/workspace/.setup/bookstore-runtime-release-evidence.json`
- `/workspace/.setup/bookstore-final-render-result.json`
- `/workspace/.setup/bookstore-docker-build-release.log`
- `/workspace/.setup/bookstore-local-release-start.log`
- `/workspace/.setup/bookstore-local-backup-seeded.log`
- `/workspace/.setup/bookstore-seed-container-idempotent.log`
- `/workspace/.setup/bookstore-image-export.log`

后续有 SSH 通道的环境仍需先检查主机资源与既有 nginx 形态，校验镜像归档，加载镜像、检查挂载权限、创建真实运行配置、安装独立域名 vhost 和有效证书，再做远端就绪与完整工作流验收。此处不把本地通过替代远端部署。
