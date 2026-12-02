#!/bin/bash
set -e
cd /mnt/d/rbq/RunHe/app/RknnVision/signature
L=/opt/ohos-clt/command-line-tools/sdk/default/openharmony/toolchains/lib
T=/opt/ohos-clt/command-line-tools/sdk/default/openharmony/toolchains/lib
# sign profile: profile signing cert + key are shipped in toolchains as a pem
java -jar $L/hap-sign-tool.jar sign-profile \
  -mode localSign \
  -keyAlias "openharmony application profile debug" -keyPwd 123456 \
  -profileCertFile "$T/OpenHarmonyProfileDebug.pem" \
  -inFile profile-unsigned.json \
  -outFile OpenHarmonyDebugProfile.p7b \
  -signAlg SHA256withECDSA \
  -keystoreFile OpenHarmony.p12 -keystorePwd 123456
echo profile signed
# re-sign hap with new profile
OUT=/mnt/d/rbq/RunHe/app/RknnVision/entry/build/default/outputs/default
java -jar $L/hap-sign-tool.jar sign-app \
  -mode localSign \
  -keyAlias "openharmony application release" -keyPwd 123456 \
  -appCertFile app_debug_cert.cer \
  -profileFile OpenHarmonyDebugProfile.p7b \
  -inFile "$OUT/entry-default-unsigned.hap" \
  -outFile "$OUT/RknnVision-signed.hap" \
  -signAlg SHA256withECDSA \
  -keystoreFile OpenHarmony.p12 -keystorePwd 123456
echo hap signed
