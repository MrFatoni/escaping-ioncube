PHP_ARG_ENABLE(ARM_decoder, whether to enable ARM_decoder,
[  --enable-ARM_decoder   Enable ARM_decoder])

if test "$PHP_ARM_DECODER" != "no"; then
  PHP_NEW_EXTENSION(ARM_decoder, arm_decoder.c, $ext_shared)
fi
