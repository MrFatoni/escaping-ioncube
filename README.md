REQUIREMENTS
------------
- PHP 8.2 with php8.2-dev
- ionCube Loader v13.0.1 for PHP 8.2 (ARM64)
  Download: https://downloads.ioncube.com/loader_downloads/ioncube_loaders_lin_arm64.tar.gz
- build-essential, autoconf, php8.2-dev

INSTALLATION
------------

1. Build the extension:

   cd /home/ciki/FINAL/source
   phpize8.2
   ./configure --enable-ARM_decoder --with-php-config=/usr/bin/php-config8.2
   make -j$(nproc)

   # Output: modules/ARM_decoder.so

2. Ensure ionCube Loader is installed:

   zend_extension = ioncube_loader_lin_8.2.so
   # Add to /etc/php/8.2/cli/conf.d/ or load via -d flag

USAGE
-----

Decode a single file:
```bash
   php8.2 -n \
     -d "zend_extension=/usr/lib/php/20220829/ioncube_loader_lin_8.2.so" \
     -d "extension=/home/ciki/FINAL/source/modules/ARM_decoder.so" \
     target_file.php
```

Combine output by class and clean up intermediates:

   ```bash
   python3 /home/ciki/FINAL/scripts/combine_dumps.py
   ```

All-in-one command:
```bash
   php8.2 -n \
     -d "zend_extension=/usr/lib/php/20220829/ioncube_loader_lin_8.2.so" \
     -d "extension=/home/ciki/FINAL/source/modules/ARM_decoder.so" \
     -d "display_errors=0" \
     file.php 2>&1 > /dev/null && \
   python3 /home/ciki/FINAL/scripts/combine_dumps.py
```

```bash
grep -rl --include="*.php" "if(extension_loaded('ionCube Loader'))" /var/www/html \
  --exclude-dir=vendor \
  | while read -r target_file; do
    echo "Running decoder on: $target_file"
    php8.2 -n \
      -d "zend_extension=/usr/lib/php/20220829/ioncube_loader_lin_8.2.so" \
      -d "extension=/home/ciki/FINAL/source/modules/ARM_decoder.so" \
      "$target_file"
  done
```




OUTPUT
------

arm_decoder_output/
  opcodes/*.txt         - Raw per-function dumps (kept for reference)
  combined/*.txt        - Combined class files (one file per class)

Combined file format:

   // ARM_decoder - ClassName
   // ============================================================

   Class: ClassName
   Function: methodName
   Source: /path/to/file.php

   [SUMMARY]       - Function metadata (args, vars, T, lits, flags)
   [ARGS]          - Parameter names and types
   [VARS]          - Compiled variable names
   [LITERALS]      - ALL decrypted string constants
   [OPCODES_TYPE]  - ionCube VM notice

The [LITERALS] section contains ALL decrypted strings used by the
function, including class names, function names, SQL queries, API
URLs, configuration keys, error messages, and more.