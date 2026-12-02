#!/bin/bash
# Generate OpenHarmony debug signing material for RknnVision using the
# official OpenHarmony PKI bundled with the SDK (keystore pw 123456).
set -e
L=/opt/ohos-clt/command-line-tools/sdk/default/openharmony/toolchains/lib
SIG=/mnt/d/rbq/RunHe/app/RknnVision/signature
mkdir -p $SIG
cd $SIG

cp -f $L/OpenHarmony.p12 .

# 1. export app-signing cert (matches "openharmony application release" key)
keytool -exportcert -rfc -alias "openharmony application release" \
  -keystore OpenHarmony.p12 -storepass 123456 -storetype PKCS12 \
  -file OpenHarmonyAppRelease.cer

# 2. export profile-debug signing cert (pairs with profile debug key)
keytool -exportcert -rfc -alias "openharmony application profile debug" \
  -keystore OpenHarmony.p12 -storepass 123456 -storetype PKCS12 \
  -file OpenHarmonyProfileDebugCert.cer

# 3. fill debug profile: bundle name, board UDID, validity to 2035
python3 <<PYEOF
import json
cert = open('$SIG/OpenHarmonyAppRelease.cer').read()
profile = {
    "version-name": "2.0.0",
    "version-code": 2,
    "uuid": "fe686e1b-3770-4824-a938-961b140a7c98",
    "validity": {"not-before": 1610519532, "not-after": 2046432000},
    "type": "debug",
    "bundle-info": {
        "developer-id": "OpenHarmony",
        "development-certificate": cert,
        "bundle-name": "com.runhe.rknnvision",
        "apl": "normal",
        "app-feature": "hos_normal_app"
    },
    "acls": {"allowed-acls": [""]},
    "permissions": {"restricted-permissions": [""]},
    "debug-info": {
        "device-ids": ["27E3045899E9BCA045DA2BBB7BC7A2B601FA3C713D03E9452A52208C1F295164"],
        "device-id-type": "udid"
    },
    "issuer": "pki_internal"
}
json.dump(profile, open('$SIG/profile-unsigned.json', 'w'), indent=4)
print('profile written')
PYEOF

echo "--- material ready:"
ls -la $SIG
