#!/bin/bash
L=/opt/ohos-clt/command-line-tools/sdk/default/openharmony/toolchains/lib
SIG=/mnt/d/rbq/RunHe/app/RknnVision/signature
OUT=/mnt/d/rbq/RunHe/app/RknnVision/entry/build/default/outputs/default
java -jar $L/hap-sign-tool.jar sign-app \
  -mode localSign \
  -keyAlias "openharmony application release" -keyPwd 123456 \
  -appCertFile "$SIG/app_debug_cert.cer" \
  -profileFile "$SIG/OpenHarmonyDebugProfile.p7b" \
  -inFile "$OUT/entry-default-unsigned.hap" \
  -outFile "$OUT/RknnVision-signed.hap" \
  -signAlg SHA256withECDSA \
  -keystoreFile "$SIG/OpenHarmony.p12" -keystorePwd 123456
