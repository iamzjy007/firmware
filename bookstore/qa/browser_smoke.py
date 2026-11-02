#!/usr/bin/env python3
"""Real browser acceptance against a local server using an isolated data dir.

No production credentials are accepted or saved. Temporary identities and a
clearly labelled QA church are created in the selected local test database.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import time
from urllib.parse import urlsplit
from urllib.request import Request, urlopen


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--base-url", default="http://127.0.0.1:8000")
    parser.add_argument("--data-dir", required=True)
    parser.add_argument("--output-dir", default=str(Path(__file__).parent / "artifacts"))
    parser.add_argument("--chromium", default="/usr/bin/chromium")
    parser.add_argument("--keep-fixtures", action="store_true")
    args = parser.parse_args()
    if urlsplit(args.base_url).hostname not in ("127.0.0.1", "localhost"):
        parser.error("This fixture-mutating browser suite accepts localhost only.")
    backend = Path(__file__).resolve().parents[1] / "backend"
    os.environ.setdefault("DJANGO_DEBUG", "1")
    os.environ["BOOKSTORE_DATA_DIR"] = str(Path(args.data_dir).resolve())
    os.environ.setdefault("DJANGO_SETTINGS_MODULE", "config.settings")
    sys.path.insert(0, str(backend))
    import django
    django.setup()
    from django.contrib.auth import get_user_model
    from library.models import AuditEvent, Content, Job, Membership, Tenant
    from playwright.sync_api import sync_playwright, expect

    output = Path(args.output_dir)
    output.mkdir(parents=True, exist_ok=True)
    for old in ("storefront.png", "admin-workspace.png"):
        (output / old).unlink(missing_ok=True)
    run = secrets.token_hex(6)
    owner_name, reader_name = "qa_owner_" + run, "qa_reader_" + run
    owner_password, reader_password = secrets.token_urlsafe(24), secrets.token_urlsafe(24)
    slug, tenant_name = "qa-browser-" + run, "验收教会 · 自创测试内容"
    owner = get_user_model().objects.create_user(owner_name, password=owner_password)
    tenant = Tenant.objects.create(name=tenant_name, slug=slug, description="浏览器自动验收创建的独立教会空间，仅含自创测试资料。")
    Membership.objects.create(user=owner, tenant=tenant, role="owner")
    title, announcement = "浏览器验收 · 阅读与盼望 " + run, "浏览器验收 · 本周欢迎 " + run
    result = {"started_utc": datetime.now(timezone.utc).isoformat(), "base_url": args.base_url, "steps": [], "page_errors": [], "server_errors": [], "fixture_notice": "Only synthetic QA accounts/content; no existing firmware connection tested."}
    failed = None

    def step(name):
        result["steps"].append({"name": name, "status": "passed"})

    def login(page, username, password):
        page.get_by_role("button", name="登录 / 注册").click()
        page.get_by_label("用户名", exact=True).fill(username)
        page.get_by_label("密码", exact=True).fill(password)
        page.get_by_test_id("auth-submit").click()
        expect(page.locator(".user-label")).to_contain_text(username)

    def logout(page):
        page.get_by_role("button", name="退出登录", exact=True).click()
        # A click starts an async mutation; a hard navigation before this
        # acknowledgement can cancel logout rather than exercise its result.
        expect(page.get_by_role("button", name="登录 / 注册")).to_be_visible()

    def create(page, route, heading, body=None, file=None, wait_saved=True):
        page.goto(args.base_url + route)
        page.get_by_test_id("create-content").click()
        dialog = page.get_by_role("dialog", name="创建内容")
        dialog.get_by_label("标题", exact=True).fill(heading)
        dialog.get_by_label("权利人 / 来源", exact=True).fill("QA 自创验收素材")
        dialog.get_by_label("授权与使用声明", exact=True).fill("本内容为自动测试自创，可用于本次验收与截图。")
        if body is not None:
            dialog.get_by_label("正文内容", exact=True).fill(body)
        if file is not None:
            dialog.locator('input[type="file"]').set_input_files(file)
        dialog.get_by_test_id("save-content").click()
        # On a failed upload after successful draft creation the UI intentionally
        # changes its accessible name from Create to Edit to preserve the ID.
        dialog = page.locator(".editor-modal")
        if wait_saved:
            expect(dialog).not_to_be_visible()
        return dialog

    def publish(page, heading):
        page.get_by_role("button", name="提交审核 " + heading, exact=True).click()
        page.get_by_role("button", name="审核通过 " + heading, exact=True).click()
        page.get_by_role("button", name="发布 " + heading, exact=True).click()
        expect(page.locator("tr").filter(has_text=heading)).to_contain_text("已发布")

    try:
        with sync_playwright() as playwright:
            # This managed executor blocks network-service subprocess sockets.
            # Single-process Chromium performs real local HTTP requests; remote
            # requests are explicitly refused below, and no policy is changed.
            browser = playwright.chromium.launch(executable_path=args.chromium, headless=True, args=["--no-sandbox", "--disable-crashpad-for-testing", "--disable-dev-shm-usage", "--single-process", "--no-zygote", "--disable-features=NetworkServiceSandbox", "--proxy-server=direct://"])
            context = browser.new_context(viewport={"width": 1440, "height": 1050}, locale="zh-CN")
            context.route("**/*", lambda route: route.continue_() if urlsplit(route.request.url).hostname in ("127.0.0.1", "localhost") else route.abort())
            page = context.new_page()
            page.set_default_timeout(20000)
            page.on("pageerror", lambda error: result["page_errors"].append(str(error)))
            page.on("response", lambda response: result["server_errors"].append({"status": response.status, "path": urlsplit(response.url).path}) if response.status >= 500 and response.headers.get("x-qa-fault") != "temporary-503" else None)
            page.goto(args.base_url)
            expect(page.locator("h1").first).to_be_visible()
            page.get_by_role("button", name="登录 / 注册").click()
            page.get_by_role("button", name="免费注册", exact=True).click()
            page.get_by_label("用户名", exact=True).fill(reader_name)
            page.get_by_label("密码", exact=True).fill(reader_password)
            page.get_by_test_id("auth-submit").click()
            expect(page.locator(".user-label")).to_contain_text(reader_name)
            page.goto(args.base_url + "/admin/books")
            expect(page.get_by_text("这间工作台，需要一把专属钥匙", exact=True)).to_be_visible()
            step("registration creates a personal account without management privilege")
            logout(page)
            page.goto(args.base_url)
            page.get_by_role("button", name="登录 / 注册").click()
            page.get_by_label("用户名", exact=True).fill(owner_name)
            page.get_by_label("密码", exact=True).fill("intentionally-wrong-password")
            page.get_by_test_id("auth-submit").click()
            expect(page.get_by_role("dialog").get_by_role("alert")).to_be_visible()
            page.get_by_label("密码", exact=True).fill(owner_password)
            page.get_by_test_id("auth-submit").click()
            expect(page.locator(".user-label")).to_contain_text(owner_name)
            step("incorrect password stays recoverable; correct login rotates usable session")

            page.goto(args.base_url + "/admin/books")
            expect(page.get_by_test_id("create-content")).to_be_visible()
            page.reload()
            expect(page.get_by_test_id("create-content")).to_be_visible()
            step("direct navigation and reload of /admin/books serve the authenticated Vue workspace")
            create(page, "/admin/books", title, file={"name": "browser-qa.txt", "mimeType": "text/plain", "buffer": "第一章 盼望\n这是一份自创的中文浏览器验收资料。\n第二章 阅读\n愿每一份内容都能可靠抵达。".encode()})
            env = dict(os.environ)
            subprocess.run([sys.executable, str(backend / "manage.py"), "process_jobs", "--once"], env=env, check=True, capture_output=True, text=True, timeout=150)
            deadline = time.monotonic() + 120
            book = None
            while time.monotonic() < deadline:
                response = page.evaluate("""async url => { const r = await fetch(url, {credentials:'same-origin'}); return {status:r.status, data:await r.json()}; }""", args.base_url + "/api/v1/contents/?manage=1&search=" + run)
                if response["status"] != 200:
                    raise AssertionError(f"Owner content query status {response['status']}")
                book = next((item for item in response["data"]["results"] if item["title"] == title), None)
                if book and book["status"] == "ready":
                    break
                if book and book["status"] == "failed":
                    raise AssertionError("The uploaded TXT conversion failed")
                page.wait_for_timeout(250)
            if not book or book["status"] != "ready":
                raise AssertionError("Conversion did not reach ready within deadline")
            page.reload()
            publish(page, title)
            step("UI TXT upload executes real worker conversion, manual review and publication")
            page.screenshot(path=str(output / "admin-workspace.png"), full_page=True, mask=[page.locator(".user-label")], mask_color="#f4f2eb")
            page.set_viewport_size({"width": 1365, "height": 768})
            page.screenshot(path=str(output / "admin-1365x768.png"), full_page=True, mask=[page.locator(".user-label")], mask_color="#f4f2eb")
            result["sidebar_geometry"] = page.locator(".admin-sidebar").evaluate("""el => {const n=el.querySelector('nav').getBoundingClientRect(), f=el.querySelector('.sidebar-bottom').getBoundingClientRect(); return {nav_bottom:n.bottom,footer_top:f.top,footer_bottom:f.bottom,viewport_height:innerHeight,overlap:n.bottom>f.top+1,clipped:f.bottom>innerHeight+1};}""")
            page.set_viewport_size({"width": 1440, "height": 1050})

            create(page, "/admin/announcements", announcement, body="这是本周的自创验收公告，欢迎每一个家庭。")
            publish(page, announcement)
            step("church announcement is created, reviewed and published through real controls")

            injected = {"done": False}
            def jitter(route):
                if not injected["done"] and urlsplit(route.request.url).path == "/api/v1/contents/":
                    injected["done"] = True
                    route.fulfill(status=503, content_type="application/json", headers={"X-QA-Fault": "temporary-503"}, body=json.dumps({"detail": "QA: temporary service interruption"}))
                else:
                    route.continue_()
            page.goto(args.base_url + "/admin/books")
            expect(page.locator("tr").filter(has_text=title)).to_be_visible()
            page.wait_for_load_state("networkidle")
            page.route("**/api/v1/contents/**", jitter)
            page.get_by_role("button", name="刷新工作台", exact=True).click()
            expect(page.get_by_role("alert")).to_contain_text("temporary service interruption")
            if not injected["done"]:
                raise AssertionError("The planned 503 fault did not reach a real UI request")
            page.unroute("**/api/v1/contents/**", jitter)
            page.get_by_role("button", name="重试", exact=True).click()
            expect(page.locator("tr").filter(has_text=title)).to_be_visible()
            step("temporary 503 shows an actionable error and retry restores the existing data")

            upload_fault = {"done": False}
            def interrupt_upload(route):
                if not upload_fault["done"] and route.request.method == "POST" and urlsplit(route.request.url).path.endswith("/upload/"):
                    upload_fault["done"] = True
                    route.abort("connectionreset")
                else:
                    route.continue_()
            page.route("**/api/v1/contents/*/upload/", interrupt_upload)
            retry_title = "上传重试验收 " + run
            dialog = create(page, "/admin/books", retry_title, file={"name": "retry-qa.txt", "mimeType": "text/plain", "buffer": "第一章\n网络中断后重试上传的自创内容。".encode()}, wait_saved=False)
            expect(dialog.get_by_role("alert")).to_be_visible()
            expect(dialog.get_by_label("标题", exact=True)).to_have_value(retry_title)
            if not upload_fault["done"]:
                raise AssertionError("Upload fault was not applied to a real upload")
            page.unroute("**/api/v1/contents/*/upload/", interrupt_upload)
            dialog.get_by_test_id("save-content").click()
            expect(dialog).not_to_be_visible()
            retry_rows = page.evaluate("""async url => (await fetch(url,{credentials:'same-origin'})).json()""", args.base_url + "/api/v1/contents/?manage=1&search=" + run)
            if sum(item["title"] == retry_title for item in retry_rows["results"]) != 1:
                raise AssertionError("Retrying an interrupted upload duplicated its already-created draft")
            subprocess.run([sys.executable, str(backend / "manage.py"), "process_jobs", "--once"], env=env, check=True, capture_output=True, text=True, timeout=150)
            step("an interrupted upload preserves the form and retries the same draft without duplication")

            logout(page)
            page.goto(args.base_url)
            expect(page.get_by_test_id("book-card").filter(has_text=title)).to_be_visible()
            page.screenshot(path=str(output / "storefront.png"), full_page=True)
            login(page, reader_name, reader_password)
            page.goto(args.base_url + "/church/" + slug)
            page.get_by_test_id("subscribe-church").click()
            page.get_by_role("button", name="保存订阅", exact=True).click()
            expect(page.get_by_test_id("subscribe-church")).to_contain_text("已订阅")
            page.goto(args.base_url + "/library")
            card = page.get_by_test_id("book-card").filter(has_text=title)
            expect(card).to_be_visible()
            card.click()
            link = page.get_by_role("link", name="下载成品", exact=True)
            expect(link).to_be_visible()
            download = page.evaluate("""async url => { const r=await fetch(url,{credentials:'same-origin'}); const data=await r.arrayBuffer(); const digest=await crypto.subtle.digest('SHA-256',data); return {status:r.status,size:data.byteLength,hash:Array.from(new Uint8Array(digest),b=>b.toString(16).padStart(2,'0')).join('')}; }""", args.base_url + link.get_attribute("href"))
            if download["status"] != 200 or download["hash"] != book["file_sha256"]:
                raise AssertionError("Subscriber download did not match the generated EPB artifact")
            page.get_by_role("button", name="关闭预览", exact=True).click()
            step("voluntary subscription populates personal library and downloads the real checked artifact")

            held = []
            detail_pattern = "**/api/v1/contents/" + str(book["id"]) + "/"
            def delay_real_detail(route):
                # Obtain the real authorized response, then delay delivery to
                # the browser across close/logout. No response data is invented.
                headers = {key:value for key,value in route.request.all_headers().items() if key.lower() not in ("host", "connection", "accept-encoding", "content-length")}
                with urlopen(Request(route.request.url, headers=headers), timeout=10) as response:
                    held.append((route, response.status, response.headers.get("Content-Type", "application/json"), response.read()))
            page.route(detail_pattern, delay_real_detail)
            card.click()
            expect(page.get_by_text("正在读取内容…", exact=True)).to_be_visible()
            page.get_by_role("button", name="关闭预览", exact=True).click()
            logout(page)
            if not held:
                raise AssertionError("The delayed real detail response was not captured")
            for route, status, content_type, body in held:
                try:
                    route.fulfill(status=status, content_type=content_type, body=body)
                except Exception:
                    # AbortController may already have cancelled the closed view.
                    if route.request.failure is None:
                        raise
            page.unroute(detail_pattern, delay_real_detail)
            expect(page.locator(".preview-modal")).to_have_count(0)
            expect(page.get_by_role("button", name="登录 / 注册")).to_be_visible()
            step("a delayed real preview response cannot reopen closed content after logout")
            login(page, reader_name, reader_password)
            page.goto(args.base_url + "/church/" + slug)
            page.get_by_test_id("subscribe-church").click()
            page.get_by_role("button", name="取消教会订阅", exact=True).click()
            expect(page.get_by_test_id("subscribe-church")).to_contain_text("自愿订阅")
            page.goto(args.base_url + "/library")
            expect(page.get_by_test_id("book-card").filter(has_text=title)).to_have_count(0)
            page.get_by_role("button", name="设备 API", exact=False).click()
            page.get_by_role("button", name="登记实验设备", exact=True).click()
            page.get_by_label("设备名称", exact=True).fill("QA Cloud API Only")
            # Deliberately leave serial empty: this is a real optional UI field.
            page.get_by_role("button", name="创建云端开发身份", exact=True).click()
            expect(page.get_by_role("heading", name="请保存 QA Cloud API Only 的令牌", exact=True)).to_be_visible()
            page.get_by_role("button", name="已妥善保存，关闭", exact=True).click()
            expect(page.locator(".token-box")).to_have_count(0)
            device_card = page.locator(".device-card").filter(has_text="QA Cloud API Only")
            expect(device_card).to_be_visible()
            device_card.get_by_role("button", name="撤销登记", exact=True).click()
            page.get_by_role("button", name="确认撤销", exact=True).click()
            expect(device_card).to_have_count(0)
            step("optional serial creates a scoped cloud API identity; one-time token closes and revocation removes it")
            page.get_by_role("button", name="退出登录", exact=True).click()
            expect(page.get_by_role("button", name="登录 / 注册")).to_be_visible()
            step("unsubscribe removes the church library entry and logout clears the session")
            if result["page_errors"] or result["server_errors"]:
                raise AssertionError("Unexpected browser runtime or actual HTTP 5xx errors occurred")
            if result.get("sidebar_geometry", {}).get("overlap") or result.get("sidebar_geometry", {}).get("clipped"):
                raise AssertionError("Sidebar navigation/footer overlap or clip at 1365×768")
            result["status"] = "passed"
            result["browser_version"] = browser.version
            context.close()
            browser.close()
    except Exception as error:
        failed = error
        result["status"] = "failed"
        result["error"] = str(error).replace(owner_password, "[redacted]").replace(reader_password, "[redacted]")
    finally:
        result["finished_utc"] = datetime.now(timezone.utc).isoformat()
        result["screenshots"] = [name for name in ("storefront.png", "admin-workspace.png") if (output / name).is_file()]
        (output / "browser-result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
        if not args.keep_fixtures:
            try:
                owned = Content.objects.filter(tenant=tenant)
                files = [Path(field.path) for content in owned for field in (content.source, content.artifact) if field]
                Job.objects.filter(content__tenant=tenant).delete()
                owned.delete()
                AuditEvent.objects.filter(tenant=tenant).delete()
                tenant.delete()
                get_user_model().objects.filter(username__in=[owner_name, reader_name]).delete()
                for file in files:
                    file.unlink(missing_ok=True)
            except Exception as cleanup_error:
                result["cleanup_error"] = str(cleanup_error)
                if failed is None:
                    failed = cleanup_error
                    result["status"] = "failed"
            (output / "browser-result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
        print(json.dumps({"status": result["status"], "steps_passed": len(result["steps"]), "report": str(output / "browser-result.json")}, ensure_ascii=False))
    if failed:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
