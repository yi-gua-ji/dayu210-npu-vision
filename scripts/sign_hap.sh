#!/bin/bash
# Build unsigned hap then sign with the OpenHarmony PKI material.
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

# app cert chain: leaf -> application CA -> root CA
if [ ! -f "$SIG/OpenHarmonyAppReleaseChain.cer" ]; then
  keytool -exportcert -rfc -alias "openharmony application release" \
    -keystore $SIG/OpenHarmony.p12 -storepass 123456 -storetype PKCS12 \
    -file $SIG/OpenHarmonyAppRelease.cer
  keytool -exportcert -rfc -alias "cacert" \
    -keystore $SIG/OpenHarmony.p12 -storepass 123456 -storetype PKCS12 \
    -file $SIG/OpenHarmonyAppCA.cer
  keytool -exportcert -rfc -alias "openharmony application root ca" \
    -keystore $SIG/OpenHarmony.p12 -storepass 123456 -storetype PKCS12 \
    -file $SIG/OpenHarmonyAppRootCA.cer
  cat $SIG/OpenHarmonyAppRelease.cer $SIG/OpenHarmonyAppCA.cer $SIG/OpenHarmonyAppRootCA.cer > $SIG/OpenHarmonyAppReleaseChain.cer
fi

echo "=== sign profile ==="
java -jar $L/hap-sign-tool.jar sign-profile \
  -mode localSign \
  -keyAlias "openharmony application profile debug" -keyPwd 123456 \
  -profileCertFile "$L/OpenHarmonyProfileDebug.pem" \
  -inFile "$SIG/profile-unsigned.json" \
  -signAlg SHA256withECDSA \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 \
  -outFile "$SIG/OpenHarmonyDebugProfile.p7b" 2>&1 | tail -3

echo "=== build unsigned hap ==="
hvigorw --mode module -p module=entry@default -p product=default assembleHap --no-daemon 2>&1 | tail -2

echo "=== sign app ==="
java -jar $L/hap-sign-tool.jar sign-app \
  -mode localSign \
  -keyAlias "openharmony application release" -keyPwd 123456 \
  -appCertFile "$SIG/OpenHarmonyAppReleaseChain.cer" \
  -profileFile "$SIG/OpenHarmonyDebugProfile.p7b" \
  -inFile "$OUT/entry-default-unsigned.hap" \
  -outFile "$OUT/RknnVision-signed.hap" \
  -signAlg SHA256withECDSA \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456 2>&1 | tail -3

echo "=== result:"
ls -la "$OUT" | grep hap
