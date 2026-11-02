# 橄榄书房：书城、教会内容与电子纸素材管理

本目录是一套独立的 Django 5.2 LTS + Vue 3 应用，与原 ESP32 固件分开构建。先以 SQLite WAL、单 Web 进程和单转换 worker 做低配服务器试点；不要求新增 MySQL、Redis 或替换服务器现有 nginx。

当前交付是可本地验证的 Web 与内容服务，**尚未部署到阿里云，也没有接通现有阅读器固件的云端订阅客户端**。`book.zjy7.top` 是计划域名；公网 IP 上现有“金睿企福商城”必须保持原样。设备接口与模拟回执不代表实体设备已接入；这里的手机 Web 页面也不是已经注册、审核和发布的微信小程序。

## 主要工作流

- 公共书城：浏览、搜索已发布且有权访问的书籍与教会内容。
- 平台/教会管理：账户、租户成员和角色，书籍、公告、主日、诗班及相框内容管理；草稿、审核、发布、定时生效、到期和撤回。
- 内容处理：上传后进入独立任务队列，生成阅读器可用的 EPB 或相框 JPEG；页面展示任务状态，失败不发布为有效成品。原稿与未授权成品保存在私有目录，经鉴权 API 下载。
- 家庭侧：自愿订阅教会栏目，管理个人内容与设备授权；订阅不等于会籍，不授予内部成员权限。
- 设备服务：带独立 token 获取清单和提交回执。现有 ESP32 固件尚需另做云端同步、缓存、撤回和离线流程对接。

内容授权字段只是运营记录，不代替出版方授权或人工核验。本项目不自动提供有版权的书籍目录、商业支付、真实短信/微信登录、实时天气供应商或完整教会财务系统。

## 本地开发

从本仓库根目录运行，Python 使用独立虚拟环境：

```bash
python3 -m venv .venv-bookstore
.venv-bookstore/bin/pip install -r bookstore/backend/requirements.txt
export DJANGO_DEBUG=1
export DJANGO_SECRET_KEY=local-development-only-key
export DJANGO_ALLOWED_HOSTS=localhost,127.0.0.1
export BOOKSTORE_DATA_DIR="$PWD/bookstore/backend/var"
.venv-bookstore/bin/python bookstore/backend/manage.py migrate
.venv-bookstore/bin/python bookstore/backend/manage.py runserver 127.0.0.1:8000
```

另开终端运行转换 worker：

```bash
# 使用同一虚拟环境与上面的环境设置。
.venv-bookstore/bin/python bookstore/backend/manage.py process_jobs
```

前端另开终端：

```bash
cd bookstore/frontend
npm ci
npm run dev
```

开发代理把 `/api` 送到本机 8000 端口。图片/PDF/相框处理还需要 Pillow、Poppler、中文 Noto 字体和 Linux `libseccomp2`；Docker 镜像包含这些运行依赖。EPB 转换复用仓库 `firmware/tools/epb` 的真实工具，不维护第二份实现。Windows 可用 Docker Desktop/WSL2；进程资源限制与隔离以 Linux 容器为验证目标，不把 Windows 本机行为当作已验证等价。

## 低配主机部署

推荐先在构建机生成镜像，再把镜像归档传到服务器加载。服务器只运行以下两个容器：

| 进程 | 初始上限 | 目的 |
|---|---|---|
| web | 256 MiB；Gunicorn 1 worker × 2 threads | API、Vue 成品和 WhiteNoise 静态资源 |
| worker | 384 MiB；一次处理一个任务 | 转换、校验、图片渲染；子进程约束包含在该容器上限内 |

这是保守配置起点，**不是服务器实测可用内存**。还需给现有商城、nginx、系统和 Docker 留出余量；不要把 256+384 MiB 视为整机唯一开销。低内存或超限任务应失败并保留可解释状态，不能自动增加并发。

1. 在有网络的构建环境，从仓库根目录执行：

```bash
python3 bookstore/deploy/init-config.py --output /tmp/bookstore-build.env \
  --data-dir /tmp/bookstore-build-data --image epdiy-bookstore:RELEASE_TAG
BOOKSTORE_ENV_FILE=/tmp/bookstore-build.env bash bookstore/deploy/deploy.sh build
BOOKSTORE_ENV_FILE=/tmp/bookstore-build.env bash bookstore/deploy/export-image.sh /tmp/bookstore-RELEASE_TAG.tar.gz
```

`RELEASE_TAG` 用唯一版本/提交号，不要用一个不断覆盖的标签承担回滚。托管云构建须按运行环境注入代理和 CA；见 [运维说明](deploy/OPERATIONS.md)，不能关闭 TLS 校验。

2. 在目标服务器校验 `.sha256` 后加载镜像，保留旧版本镜像：

```bash
sha256sum -c bookstore-RELEASE_TAG.tar.gz.sha256
gzip -dc bookstore-RELEASE_TAG.tar.gz | docker load
```

3. 将本仓库放到服务器的独立源码目录，创建运行配置，然后启动。以下命令假定当前在**仓库根目录**：

```bash
python3 bookstore/deploy/init-config.py --output /opt/epdiy-bookstore/runtime.env \
  --data-dir /opt/epdiy-bookstore/data --hostname book.zjy7.top \
  --image epdiy-bookstore:RELEASE_TAG
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env bash bookstore/deploy/deploy.sh up
```

如果当前在 `bookstore/`，对应路径是 `deploy/init-config.py` 与 `bash deploy/deploy.sh up`。脚本与调用目录无关，配置文件须是权限 0600。首次准备数据目录需要主机上有权限创建 UID/GID 10001 可写的目录；脚本不递归更改未知现有目录的所有权。

`up` 执行预迁移备份（已有 DB 时）、停止本应用、数据库迁移、`collectstatic`、过期数据清理和启动就绪检查。它不会修改现有 nginx、DNS、安全组或证书。迁移或检查失败会报错，不会宣称上线成功。

4. 安全创建初始管理员：

```bash
python3 bookstore/deploy/make-admin-env.py --output /opt/epdiy-bookstore/bootstrap.admin.env
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env \
  bash bookstore/deploy/init-admin.sh /opt/epdiy-bookstore/bootstrap.admin.env
```

密码随机生成在私有文件中，命令不打印密码。也可加 `--prompt-password` 在受控终端无回显输入。通过安全方式保管后清除一次性文件；不要提交、贴入聊天或放进 shell 命令历史。已有管理员不会被此命令悄悄重置密码。**公网管理员登录必须等 HTTPS 有效后开放。**

## 域名与 nginx

- DNS：为 `book.zjy7.top` 添加 A 记录到实际服务器公网 IPv4（计划使用 `47.103.198.53`，仍需由主机所有者核实）。只有主机确有可达 IPv6 时才配置 AAAA；错误的 AAAA 会让部分终端访问失败。
- 本次不把公网 IP 的默认站点改成书城。新增独立 `server_name book.zjy7.top` vhost；DNS 未生效时可用带 Host 的请求检查这个新 vhost。
- 阿里云安全组按需放行 80/443；应用 18080 仅绑定 `127.0.0.1`，不开放给公网。SSH 维持管理员当前受控入口，不为部署脚本扩大开放范围。
- 中国内地服务器的公网网站可能需要域名备案并完成阿里云接入手续；适用情况由运营方按服务器地域与服务类别确认。公开上线前还需确认内容授权、个人信息处理和适用的互联网宗教信息服务要求，代码与测试不代表这些许可已完成。

完整 HTTP 只读预览、HTTPS、已有容器 nginx 对接、备份、恢复及回滚步骤见 [deploy/OPERATIONS.md](deploy/OPERATIONS.md)。不要直接把配置覆盖进未知的 default vhost，也不要为申请证书停止正在服务商城的 nginx。

## 验证

```bash
python3 -m unittest discover -s bookstore/deploy/tests -v
cd bookstore/frontend && npm run build
```

从仓库根目录使用已安装 Django/Pillow 的同一虚拟环境执行内容与设备格式验收：

宿主回归还需要 Linux `gcc`/`cc`、Poppler 和中文字体；不要求精简生产镜像内安装编译器。

```bash
.venv-bookstore/bin/python -m unittest discover -s bookstore/pipeline_tests -v
.venv-bookstore/bin/python bookstore/tools/check_reader_compatibility.py
.venv-bookstore/bin/python bookstore/tools/check_seed_demo.py
.venv-bookstore/bin/python bookstore/tools/smoke_load.py http://127.0.0.1:18080 --host book.zjy7.top
```

需要可操作的演示数据时，在已初始化管理员且 worker 正运行后显式执行一次；只生成自创示例，不创建预设密码账户，不默认替用户订阅：

```bash
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env docker compose \
  --project-name epdiy-bookstore --env-file /opt/epdiy-bookstore/runtime.env \
  -f bookstore/deploy/compose.yml exec web python manage.py seed_demo \
  --username YOUR_EXISTING_ADMIN --publish --wait-seconds 60
```

转换走正常队列，只有就绪的示例会发布；重跑不重复创建、不重新公开已经撤回的示例。该命令不会导入实际有版权的书籍。

接口、租户隔离、发布和转换验收见 [qa/README.md](qa/README.md)。部署脚本/镜像的本地验证与远端上线是两种结果，当前不能因为本地容器通过就写成阿里云已部署。
