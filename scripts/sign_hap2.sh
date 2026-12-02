#!/bin/bash
# Full signing: generate fresh app cert chain signed by the bundled OpenHarmony
# Application CA, refresh the profile's development-certificate, sign profile,
# build unsigned hap, sign app.
set -e
export CLT=/opt/ohos-clt/command-line-tools
export PATH="$CLT/bin:$CLT/tool/node/bin:$PATH"
export DEVECO_SDK_HOME="/opt/ohos510"
export NODE_HOME="$CLT/tool/node"
export OHOS_BASE_SDK_HOME="/opt/ohos510"

L=/opt/ohos-clt/command-line-tools/sdk/default/openharmony/toolchains/lib
SIG=/mnt/d/rbq/RunHe/app/RknnVision/signature
OUT=/mnt/d/rbq/RunHe/app/RknnVision/entry/build/default/outputs/default
PROJ=/mnt/d/rbq/RunHe/app/RknnVision

cd "$PROJ"

echo "=== 1. generate app cert chain (new keypair, signed by bundled CA) ==="
java -jar $L/hap-sign-tool.jar generate-app-cert \
  -keyAlias "openharmony application release" -keyPwd 123456 \
  -issuer "CN=OpenHarmony Application CA, OU=OpenHarmony Team, O=OpenHarmony, C=CN" \
  -issuerKeyAlias "openharmony application ca" -issuerKeyPwd 123456 \
  -subject "CN=OpenHarmony Application Release, OU=OpenHarmony Team, O=OpenHarmony, C=CN" \
  -validity 1095 -signAlg SHA256withECDSA \
  -rootCaCertFile "$SIG/OpenHarmonyAppRootCA.cer" \
  -subCaCertFile "$SIG/OpenHarmonyAppCA.cer" \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 \
  -outForm certChain -outFile "$SIG/app_debug_cert.cer" 2>&1 | tail -2

echo "=== 2. refresh profile development-certificate with the new leaf ==="
python3 <<PYEOF
import json
chain = open('$SIG/app_debug_cert.cer').read()
certs = ['-----BEGIN CERTIFICATE-----' + c for c in chain.split('-----BEGIN CERTIFICATE-----')[1:]]
certs = [c if c.endswith('\n') else c + '\n' for c in certs]
leaf = certs[0]
p = json.load(open('$SIG/profile-unsigned.json'))
p['bundle-info']['development-certificate'] = leaf
json.dump(p, open('$SIG/profile-unsigned.json', 'w'), indent=4)
print('profile cert refreshed, chain certs:', len(certs))
PYEOF

echo "=== 3. sign profile ==="
java -jar $L/hap-sign-tool.jar sign-profile \
  -mode localSign \
  -keyAlias "openharmony application profile debug" -keyPwd 123456 \
  -profileCertFile "$L/OpenHarmonyProfileDebug.pem" \
  -inFile "$SIG/profile-unsigned.json" \
  -signAlg SHA256withECDSA \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 \
  -outFile "$SIG/OpenHarmonyDebugProfile.p7b" 2>&1 | tail -2

echo "=== 4. build unsigned hap ==="
hvigorw --mode module -p module=entry@default -p product=default assembleHap --no-daemon 2>&1 | tail -2

echo "=== 5. sign app ==="
java -jar $L/hap-sign-tool.jar sign-app \
  -mode localSign \
  -keyAlias "openharmony application release" -keyPwd 123456 \
  -appCertFile "$SIG/app_debug_cert.cer" \
  -profileFile "$SIG/OpenHarmonyDebugProfile.p7b" \
  -inFile "$OUT/entry-default-unsigned.hap" \
  -outFile "$OUT/RknnVision-signed.hap" \
  -signAlg SHA256withECDSA \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 2>&1 | tail -2

echo "=== result:"
ls -la "$OUT" | grep hap
