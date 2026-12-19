"""Private HTTPS fixture for the embedded Linux bootstrap. No GitHub writes."""
import hashlib
import http.server
import os
from pathlib import Path
import re
import ssl
import subprocess
import tempfile
import threading
import sys

root = Path(__file__).resolve().parents[2]
header = (root/'tools/launcher/texture_release.h').read_text()
url, digest, size = re.findall(r'= "([^"]+)"', header)
worker = (root/'tools/launcher/texture_bootstrap.h').read_text().split('R"XCDE(')[1].split(')XCDE"')[0]
asset = root/'build/release'/url.split('/')[-1]
assert asset.stat().st_size == int(size)
assert hashlib.sha256(asset.read_bytes()).hexdigest() == digest
calls = []

class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self,*args,**kwargs):
        super().__init__(*args,directory=str(asset.parent),**kwargs)
    def do_GET(self):
        calls.append(self.path)
        super().do_GET()

def main():
    with tempfile.TemporaryDirectory(dir=root/'build',prefix='test upscaler ') as tmp:
        base=Path(tmp)
        cert=base/'cert.pem'
        key=base/'key.pem'
        subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','1',
            '-subj','/CN=localhost','-addext','subjectAltName=IP:127.0.0.1',
            '-keyout',key,'-out',cert],check=True,stderr=subprocess.DEVNULL)
        server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Handler)
        ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cert,key)
        server.socket=ctx.wrap_socket(server.socket,server_side=True)
        threading.Thread(target=server.serve_forever,daemon=True).start()
        fixture=f'https://127.0.0.1:{server.server_port}/{asset.name}'
        mods=base/'local mods'
        cache=base/'worker cache'
        env=dict(os.environ,CURL_CA_BUNDLE=str(cert),NO_PROXY='127.0.0.1')
        def run(action='generate',dump=root/'targets',pin=digest,success=True):
            cmd=['/bin/bash','-c',worker,'xcde-upscaler',action,dump,mods,cache,fixture,pin,size]
            proc=subprocess.run(cmd,env=env)
            assert (proc.returncode==0)==success,proc.returncode
        run(dump=base/'missing',success=False)
        assert not calls
        run(pin='0'*64,success=False)
        assert not list(cache.glob('*.tar.gz')) and not (mods/'upscaled-textures').exists()
        # Seed only the isolated staging folder. Recompute examples with the shipped runtime.
        stage=mods/'.xcde-hd-staging'
        if len(sys.argv)>1:
            subprocess.run(['cp','-a','--reflink=auto',sys.argv[1],stage],check=True)
            import json, tarfile
            with tarfile.open(asset) as tar:
                rows=json.load(tar.extractfile("./build/texture-model/pack.json"))
            for row in rows:
                if row['id'] in (2848,5930,6293,6294,10633,10634,10165,10755,10056) or 'hdr' in row or 'variant' in row:
                    (stage/'checks'/(row['key']+'.dds.sha256')).unlink()
        run()
        assert len(calls)==2 and (mods/'upscaled-textures/.enable-on-install').exists()
        installed = mods/'upscaled-textures'
        assert len(list((installed/'textures').glob('*.dds.zst'))) == 7603
        assert not list((installed/'textures').glob('*.dds'))
        subprocess.run([sys.executable, root/'tools/texture_pack/verify.py',
                        root/'targets', '--mod', installed], check=True)
        server.shutdown()
        server.server_close()
        assert (cache/(digest+'.tar.gz')).is_file()
        run(success=False)
        assert len(calls)==2
        run('upscaled-textures')
        assert not (mods/'upscaled-textures').exists() and not stage.exists()
        assert not list(cache.glob('job.*[!k]'))
        print('PASS: input guard, bad digest, HTTPS download, install, activation, offline reuse, overwrite guard and deletion')

if __name__=='__main__':
    main()
