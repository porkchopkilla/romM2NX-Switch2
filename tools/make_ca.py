#!/usr/bin/env python3
"""Builds assets/ca.pak: the certificate authorities romM2NX trusts for https:// servers, as Mozilla ships them.
Only needed to refresh the list:

    pip install --upgrade certifi && python3 tools/make_ca.py        (or give the path of a cacert.pem)
"""
import base64, os, re, struct, sys
if len(sys.argv) > 1: src = sys.argv[1]
else:
    import certifi; src = certifi.where()
ders = [base64.b64decode(b) for b in re.findall(r'-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----', open(src, encoding='utf-8').read(), re.S)]
out = b'RCA1' + struct.pack('<I', len(ders)) + b''.join(struct.pack('<I', len(d)) + d for d in ders)
open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'ca.pak'), 'wb').write(out)
print(len(ders), 'authorities,', len(out), 'bytes')
