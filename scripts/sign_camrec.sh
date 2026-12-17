#!/bin/bash
# Sign CamRec HAP (same chain as RknnVision, bundle-name com.runhe.camrec).
set -e
L=/opt/ohos-clt/command-line-tools/sdk/default/openharmony/toolchains/lib
SIG=/mnt/d/rbq/RunHe/app/CamRec/signature
OUT=/mnt/d/rbq/RunHe/app/CamRec/entry/build/default/outputs/default
PROJ=/mnt/d/rbq/RunHe/app/CamRec
cd "$PROJ"

echo "=== 1. regenerate app cert (issuer DN must match CA subject byte order)"
java -jar $L/hap-sign-tool.jar generate-app-cert \
  -keyAlias "openharmony application release" -keyPwd 123456 \
  -issuer "C=CN, O=OpenHarmony, OU=OpenHarmony Team, CN=OpenHarmony Application CA" \
  -issuerKeyAlias "openharmony application ca" -issuerKeyPwd 123456 \
  -subject "CN=OpenHarmony Application Release, OU=OpenHarmony Team, O=OpenHarmony, C=CN" \
  -validity 1095 -signAlg SHA256withECDSA \
  -rootCaCertFile "$SIG/OpenHarmonyAppRootCA.cer" \
  -subCaCertFile "$SIG/OpenHarmonyAppCA.cer" \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 \
  -outForm certChain -outFile "$SIG/app_debug_cert.cer" 2>&1 | tail -1

echo "=== 2. refresh profile leaf"
python3 <<PYEOF
import json, re
chain = open('$SIG/app_debug_cert.cer').read()
certs = re.findall(r'-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----', chain, re.S)
leaf = certs[0] + ('\n' if not certs[0].endswith('\n') else '')
p = json.load(open('$SIG/profile-unsigned.json'))
p['bundle-info']['development-certificate'] = leaf
json.dump(p, open('$SIG/profile-unsigned.json', 'w'), indent=4)
print('leaf refreshed')
PYEOF

echo "=== 3. re-sign profile"
java -jar $L/hap-sign-tool.jar sign-profile \
  -mode localSign \
  -keyAlias "openharmony application profile debug" -keyPwd 123456 \
  -profileCertFile "$L/OpenHarmonyProfileDebug.pem" \
  -inFile "$SIG/profile-unsigned.json" \
  -signAlg SHA256withECDSA \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 \
  -outFile "$SIG/OpenHarmonyDebugProfile.p7b" 2>&1 | tail -1

echo "=== 4. sign app"
java -jar $L/hap-sign-tool.jar sign-app \
  -mode localSign \
  -keyAlias "openharmony application release" -keyPwd 123456 \
  -appCertFile "$SIG/app_debug_cert.cer" \
  -profileFile "$SIG/OpenHarmonyDebugProfile.p7b" \
  -inFile "$OUT/entry-default-unsigned.hap" \
  -outFile "$OUT/CamRec-signed.hap" \
  -signAlg SHA256withECDSA \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 2>&1 | tail -2
ls -la $OUT | grep hap
