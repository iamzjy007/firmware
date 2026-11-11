import requests,concurrent.futures
from pathlib import Path
base='65bb6c4b766224dfa6f2ac5552fbcc40.pdf'
urls=[f'https://datasheet.lcsc.com/datasheet/pdf/{base}?productCode=C2856837',f'https://datasheet.lcsc.com/lcsc/{base}',f'https://datasheet.lcsc.com/szlcsc/{base}',f'https://atta.szlcsc.com/upload/public/pdf/source/{base}',f'https://datasheet.lcsc.com/datasheet/pdf/{base}']
def fetch(u):
    try:
        s=requests.Session();s.trust_env=False
        r=s.get(u,headers={'User-Agent':'Mozilla/5.0','Referer':'https://www.lcsc.com/'},timeout=15)
        if r.content.startswith(b'%PDF'):
            (Path(__file__).resolve().parents[1]/'references/C2856837.pdf').write_bytes(r.content)
            return 'OK '+u
        return str(r.status_code)+' '+u
    except Exception as e:return str(e)
with concurrent.futures.ThreadPoolExecutor(max_workers=5) as ex:
    print('\n'.join(ex.map(fetch,urls)))
