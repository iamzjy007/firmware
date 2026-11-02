#!/usr/bin/env python3
"""First installation for the inspected ECS; Python 3.6+ / Docker 20.10+.
Uses only the existing daemon and a verified offline image; no host packages.
"""
from __future__ import print_function
import argparse
import hashlib
import http.client
import json
import os
from pathlib import Path
import secrets
import socket
import ssl
import subprocess
import sys
import time

IMAGE='epdiy-bookstore:pilot-20261102-final'
IMAGE_ID='sha256:ab908932dd268a62accb4c4f93d1d9596504c390967e0b8cd976c6cb75c006c8'
ARCHIVE_SHA='151e20c90a342b5eea1467a9311269f786bc3de90caeef60be1ea1a173750167'
DOMAIN='book.zjy7.top'
TARGET_IP='47.103.198.53'


def run(args, quiet=False, allow_failure=False, timeout=180):
    environment=dict(os.environ)
    for key in ['DOCKER_HOST','DOCKER_CONTEXT','DOCKER_TLS','DOCKER_TLS_VERIFY','DOCKER_CERT_PATH']:
        environment.pop(key,None)
    result=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
                          universal_newlines=True,env=environment,timeout=timeout)
    if result.returncode and not allow_failure:
        # Do not echo process arguments: some future command may contain a secret.
        raise RuntimeError('Command failed (exit {}): {}'.format(result.returncode,result.stdout[-2500:]))
    if not quiet and result.stdout:
        print(result.stdout.strip(),flush=True)
    return result


def docker(*args,**kwargs):
    return run(['docker','--host=unix:///var/run/docker.sock']+list(args),**kwargs)


def private_env(path,values):
    for value in values.values():
        if not isinstance(value,str) or '\n' in value or '\r' in value:
            raise RuntimeError('Invalid private configuration value')
    descriptor=os.open(str(path),os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600)
    with os.fdopen(descriptor,'w') as output:
        for key,value in values.items():
            output.write('{}={}\n'.format(key,value))


def digest(path):
    value=hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda:source.read(1024*1024),b''):
            value.update(block)
    return value.hexdigest()


def certificate_covers(certificate, hostname):
    # Conservative DNS SAN matching. Do not reuse a CN-only certificate.
    host = hostname.lower().rstrip('.')
    for kind, value in certificate.get('subjectAltName', ()):
        if kind != 'DNS':
            continue
        value = value.lower().rstrip('.')
        if value == host:
            return True
        if (value.startswith('*.') and value.count('*') == 1 and
                host.count('.') == value.count('.') and host.endswith(value[1:])):
            return True
    return False


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image-archive',default=str(Path(__file__).parent/'bookstore-image.tar.gz'))
    parser.add_argument('--app-dir',default='/opt/epdiy-bookstore')
    parser.add_argument('--nginx',default='wss-nginx')
    parser.add_argument('--gateway',default='172.17.0.1')
    parser.add_argument('--port',type=int,default=18080)
    parser.add_argument('--name-prefix',default='epdiy-bookstore')
    parser.add_argument('--proxy-http-port',type=int,default=80)
    parser.add_argument('--proxy-https-port',type=int,default=443)
    parser.add_argument('--skip-image-load',action='store_true',help='For an already loaded, exact verified image only.')
    args=parser.parse_args()
    if os.geteuid()!=0:
        raise RuntimeError('Run in Cloud Assistant as root.')
    if not 1024<=args.port<=65535:
        raise RuntimeError('Invalid application port')
    socket.inet_aton(args.gateway)
    root=Path(args.app_dir)
    if not root.is_absolute() or root.is_symlink() or root.exists():
        raise RuntimeError('Application directory must be absolute and NEW; existing data is preserved.')
    if root==Path('/') or root.parent==Path('/'):
        raise RuntimeError('Refusing unsafe installation directory')
    print('[1/7] Inspect existing proxy, port, disk and memory',flush=True)
    info=json.loads(docker('inspect',args.nginx,quiet=True).stdout)[0]
    if not info['State']['Running']:
        raise RuntimeError('Existing nginx is not running')
    bridge=info['NetworkSettings']['Networks'].get('bridge',{})
    if bridge.get('Gateway')!=args.gateway:
        raise RuntimeError('Existing nginx bridge gateway differs from inspected topology; stop for review.')
    mounts=[m for m in info['Mounts'] if m['Destination']=='/etc/nginx' and m.get('RW')]
    if len(mounts)!=1:
        raise RuntimeError('Expected one writable persistent /etc/nginx mount')
    nginx_root=Path(mounts[0]['Source'])
    conf_dir=nginx_root/'conf.d'
    destination=conf_dir/'zz-epdiy-bookstore.conf'
    if not conf_dir.is_dir() or destination.exists() or destination.is_symlink():
        raise RuntimeError('Nginx include directory missing or bookstore vhost already exists; no overwrite.')
    for suffix in ['web','worker']:
        if docker('container','inspect',args.name_prefix+'-'+suffix,quiet=True,allow_failure=True).returncode==0:
            raise RuntimeError('Bookstore container already exists; this script is first-install only.')
    with socket.socket(socket.AF_INET,socket.SOCK_STREAM) as probe:
        probe.bind((args.gateway,args.port))
    stat=os.statvfs(str(root.parent if root.parent.exists() else Path('/opt')))
    if stat.f_bavail*stat.f_frsize<2*1024**3:
        raise RuntimeError('Require at least 2 GiB free for image/data/recovery headroom.')
    memory={line.split(':')[0]:line.split(':')[1].strip() for line in Path('/proc/meminfo').read_text().splitlines()}
    if int(memory['MemAvailable'].split()[0])<768*1024:
        raise RuntimeError('Available RAM below 768 MiB; resource budget requires review.')
    current=docker('exec',args.nginx,'nginx','-T',quiet=True).stdout
    for line in current.splitlines():
        if line.strip().startswith('server_name ') and DOMAIN in line:
            raise RuntimeError('Domain already appears in nginx configuration; refusing duplicate site.')
    old_home=http.client.HTTPConnection('127.0.0.1',args.proxy_http_port,timeout=10)
    old_home.request('GET','/')
    old_status=old_home.getresponse().status
    old_home.close()

    print('[2/7] Verify offline image',flush=True)
    if not args.skip_image_load:
        archive=Path(args.image_archive)
        if not archive.is_file() or digest(archive)!=ARCHIVE_SHA:
            raise RuntimeError('Offline image archive missing or SHA-256 mismatch.')
        docker('load','--input',str(archive),timeout=600)
    actual=docker('image','inspect','--format','{{.Id}}',IMAGE,quiet=True).stdout.strip()
    if actual!=IMAGE_ID:
        raise RuntimeError('Loaded image ID differs from validated release.')

    print('[3/7] Generate private configuration and initialize database',flush=True)
    root.mkdir(parents=True,mode=0o700)
    data=root/'data';data.mkdir(mode=0o700);os.chown(str(data),10001,10001)
    envfile=root/'runtime.env'
    private_env(envfile,{
        'DJANGO_SECRET_KEY':secrets.token_urlsafe(48),'DJANGO_DEBUG':'0',
        'DJANGO_ALLOWED_HOSTS':DOMAIN+',127.0.0.1,localhost',
        'DJANGO_CSRF_TRUSTED_ORIGINS':'https://'+DOMAIN,'DJANGO_TRUST_PROXY':'1',
        'DJANGO_SECURE_COOKIES':'1','DJANGO_SECURE_SSL_REDIRECT':'0',
        'BOOKSTORE_DATA_DIR':'/data','GUNICORN_WORKERS':'1','GUNICORN_THREADS':'2',
        'GUNICORN_TIMEOUT':'60'})
    adminfile=root/'bootstrap.admin.env'
    private_env(adminfile,{'BOOKSTORE_ADMIN_USERNAME':'bookstore-admin',
                           'BOOKSTORE_ADMIN_PASSWORD':secrets.token_urlsafe(24)})
    common=['--user','10001:10001','--read-only','--tmpfs','/tmp:size=64m,mode=1777',
            '--cap-drop','ALL','--security-opt','no-new-privileges:true','--pids-limit','128',
            '--env-file',str(envfile),'--mount','type=bind,src='+str(data)+',dst=/data',
            '--log-opt','max-size=5m','--log-opt','max-file=3']
    for command in ['migrate','collectstatic']:
        docker('run','--rm','--network','none','--memory','256m',*(common+[IMAGE,'python','manage.py',command,'--noinput']))
    docker('run','--rm','--network','none','--memory','256m',*(common+['--env-file',str(adminfile),IMAGE,'python','manage.py','init_admin']))

    print('[4/7] Start bounded bookstore web and worker',flush=True)
    docker('run','-d','--name',args.name_prefix+'-web','--restart','unless-stopped','--init',
           '--network','bridge','--memory','256m','--cpus','0.75',
           '--publish','{}:{}:8000'.format(args.gateway,args.port),
           '--health-cmd','python /app/deploy/healthcheck.py','--health-interval','30s',
           '--health-timeout','5s','--health-retries','3',*(common+[IMAGE,'web']))
    docker('run','-d','--name',args.name_prefix+'-worker','--restart','unless-stopped','--init',
           '--network','none','--memory','384m','--cpus','0.75',*(common+[IMAGE,'worker']))
    ready=False
    for attempt in range(30):
        if docker('exec',args.name_prefix+'-web','python','/app/deploy/healthcheck.py',quiet=True,allow_failure=True).returncode==0:
            ready=True;break
        time.sleep(2)
    if not ready:
        raise RuntimeError('Bookstore readiness failed; existing nginx has not been changed.')
    docker('exec',args.name_prefix+'-web','python','manage.py','seed_demo','--publish','--wait-seconds','60',timeout=90)
    (data/'deployed-image.txt').write_text(IMAGE_ID+'\n')
    os.chown(str(data/'deployed-image.txt'),10001,10001)

    print('[5/7] Render an isolated vhost; examine existing public certificate',flush=True)
    cert=nginx_root/'ssl/wp.zjy7.top.pem'
    key=nginx_root/'ssl/wp.zjy7.top.key'
    https=False
    if cert.is_file() and key.is_file():
        try:
            certificate=ssl._ssl._test_decode_cert(str(cert))
            https=certificate_covers(certificate,DOMAIN) and ssl.cert_time_to_seconds(certificate['notAfter'])>time.time()+86400 and ssl.cert_time_to_seconds(certificate['notBefore'])<=time.time()
        except (ssl.SSLError,ValueError,KeyError):
            pass
    mode='https' if https else 'preview'
    render=['/app/deploy/render-nginx.py','--mode',mode,'--hostname',DOMAIN,
            '--upstream','{}:{}'.format(args.gateway,args.port),'--output','/host/vhost.ready.conf']
    if https:
        render+=['--tls-cert','/etc/nginx/ssl/wp.zjy7.top.pem','--tls-key','/etc/nginx/ssl/wp.zjy7.top.key']
    docker('run','--rm','--network','none','--read-only','--user','0:0','--mount',
           'type=bind,src='+str(root)+',dst=/host','--entrypoint','python',*( [IMAGE]+render ))
    text=(root/'vhost.ready.conf').read_text().replace('/var/lib/bookstore-acme','/etc/nginx/bookstore-acme')
    challenge=nginx_root/'bookstore-acme'
    challenge.mkdir(mode=0o755,exist_ok=True)
    (root/'nginx-baseline.txt').write_text('nginx_container='+args.nginx+'\ndefault_http_status='+str(old_status)+'\n')
    # O_EXCL prevents replacing another operator's concurrently created site.
    descriptor=os.open(str(destination),os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o644)
    with os.fdopen(descriptor,'w') as output:output.write(text)
    test=docker('exec',args.nginx,'nginx','-t',quiet=True,allow_failure=True)
    (root/'nginx-test.log').write_text(test.stdout)
    if test.returncode or 'conflicting server name' in test.stdout:
        destination.unlink()
        raise RuntimeError('New nginx configuration rejected; it was removed and nginx was not reloaded.')

    print('[6/7] Reload the existing proxy and verify the named site',flush=True)
    try:
        docker('exec',args.nginx,'nginx','-s','reload')
        time.sleep(2)
        site=http.client.HTTPConnection('127.0.0.1',args.proxy_http_port,timeout=10)
        site.request('GET','/',headers={'Host':DOMAIN,'Accept':'text/html'})
        response=site.getresponse();body=response.read(2*1024*1024);status=response.status;site.close()
        if https:
            if status not in (301,302,307,308):raise RuntimeError('Expected HTTP-to-HTTPS redirect')
            context=ssl.create_default_context()
            with socket.create_connection(('127.0.0.1',args.proxy_https_port),timeout=10) as sock:
                with context.wrap_socket(sock,server_hostname=DOMAIN) as secure:
                    secure.sendall(('GET /api/v1/health/ HTTP/1.1\r\nHost: '+DOMAIN+'\r\nConnection: close\r\n\r\n').encode())
                    reply=b''
                    while len(reply)<65536:
                        part=secure.recv(8192)
                        if not part:break
                        reply+=part
                    if b' 200 ' not in reply.split(b'\r\n',1)[0] or b'"ok": true' not in reply:
                        raise RuntimeError('Verified TLS readiness request failed')
        elif status!=200 or b'<div id="app"' not in body:
            raise RuntimeError('Named HTTP preview failed')
        shop=http.client.HTTPConnection('127.0.0.1',args.proxy_http_port,timeout=10)
        shop.request('GET','/');after=shop.getresponse().status;shop.close()
        if after!=old_status:raise RuntimeError('Existing default site HTTP status changed')
    except Exception:
        destination.unlink()
        docker('exec',args.nginx,'nginx','-t',quiet=True)
        docker('exec',args.nginx,'nginx','-s','reload',quiet=True)
        raise
    print('[7/7] Installation result',flush=True)
    try:addresses=socket.gethostbyname_ex(DOMAIN)[2]
    except socket.gaierror:addresses=[]
    result={'status':'https_ready' if https else 'readonly_http_preview_ready',
            'domain':DOMAIN,'dns_addresses':addresses,'dns_points_to_server':TARGET_IP in addresses,
            'https_verified':https,'image_id':actual,'default_site_status_before':old_status,
            'default_site_status_after':after,'runtime_env':str(envfile),
            'admin_credentials_file':str(adminfile),'nginx_new_vhost':str(destination),
            'notice':('HTTPS readiness verified locally through the existing proxy; confirm public DNS and access next.' if https else 'Read-only preview. Complete HTTPS before logging in. No passwords included.')}
    (root/'installation-result.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(result,ensure_ascii=False,indent=2))


if __name__=='__main__':
    try:main()
    except Exception as error:
        print('INSTALLATION STOPPED: '+str(error),file=sys.stderr)
        print('Do not rerun over the same data directory; retain it and report the non-secret error output.',file=sys.stderr)
        sys.exit(1)
