import json
import urllib.request

# Never use deployment HTTP proxies for this local readiness request.
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
request = urllib.request.Request("http://127.0.0.1:8000/api/v1/health/", headers={
    "Host": "localhost", "X-Forwarded-Proto": "https",
})
with opener.open(request, timeout=4) as response:
    result = json.load(response)
    if response.status != 200 or result.get("ok") is not True:
        raise SystemExit(1)
