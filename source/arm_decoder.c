#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#define _GNU_SOURCE
#include "php.h"
#include "php_ini.h"
#include "ext/standard/info.h"
#include "zend_compile.h"
#include "zend_execute.h"
#include "zend_extensions.h"
#include "zend_types.h"
#include "zend_string.h"
#include "zend_hash.h"
#include "zend_globals.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>
#include <dlfcn.h>
#include <sys/mman.h>

#define OUTPUT_DIR "/home/ciki/FINAL/arm_decoder_output/opcodes"
#define EXTENSION_NAME "ARM_decoder"
#define MAX_SEEN 131072

static void *seen_ptrs[MAX_SEEN];
static int seen_count = 0;

static int is_seen(void *p) {
    for (int i = 0; i < seen_count; i++)
        if (seen_ptrs[i] == p) return 1;
    return 0;
}
static void mark_seen(void *p) {
    if (seen_count < MAX_SEEN) seen_ptrs[seen_count++] = p;
}

static void (*orig_execute_ex_ptr)(zend_execute_data *) = NULL;
static zend_op_array* (*orig_compile_file_ptr)(zend_file_handle *, int) = NULL;
static int hook_installed = 0;
static char *target_file = NULL;
static int compiled_target = 0;

static void ensure_output_dir(void);
static char *safe_filename(const char *s);
static void dump_op_array_to_file(zend_op_array *oa);
static void dump_zval(FILE *fp, zval *v);
static void walk_and_dump_function_table(void);
static void walk_and_dump_class_table(void);

void arm_execute_ex(zend_execute_data *execute_data);
zend_op_array* arm_compile_file(zend_file_handle *file_handle, int type);

static int is_target(const char *name) {
    if (!target_file || !name) return 0;
    return (strcmp(name, target_file) == 0) ||
           (strstr(name, target_file) != NULL) ||
           (strstr(target_file, name) != NULL);
}

PHP_MINIT_FUNCTION(ARM_decoder) {
    ensure_output_dir();
    return SUCCESS;
}

PHP_MSHUTDOWN_FUNCTION(ARM_decoder) {
    if (hook_installed && zend_execute_ex == arm_execute_ex)
        zend_execute_ex = orig_execute_ex_ptr;
    if (target_file) free(target_file);
    return SUCCESS;
}

PHP_RINIT_FUNCTION(ARM_decoder) {
    seen_count = 0;
    compiled_target = 0;
    if (target_file) { free(target_file); target_file = NULL; }
    
    /* Hook BOTH compile and execute */
    if (zend_compile_file != arm_compile_file) {
        orig_compile_file_ptr = zend_compile_file;
        zend_compile_file = arm_compile_file;
    }
    if (zend_execute_ex != arm_execute_ex) {
        orig_execute_ex_ptr = zend_execute_ex;
        zend_execute_ex = arm_execute_ex;
    }
    hook_installed = 1;
    return SUCCESS;
}

PHP_RSHUTDOWN_FUNCTION(ARM_decoder) {
    fprintf(stderr, "[ARM_decoder] RSHUTDOWN target=%s\n", target_file ? target_file : "?");
    
    /* Walk class table - only dump classes with matching filename */
    zend_try {
        walk_and_dump_class_table();
    } zend_catch {
    } zend_end_try();
    
    zend_try {
        walk_and_dump_function_table();
    } zend_catch {
    } zend_end_try();
    
    if (zend_execute_ex == arm_execute_ex)
        zend_execute_ex = orig_execute_ex_ptr;
    if (zend_compile_file == arm_compile_file)
        zend_compile_file = orig_compile_file_ptr;
    hook_installed = 0;
    if (target_file) { free(target_file); target_file = NULL; }
    return SUCCESS;
}

PHP_MINFO_FUNCTION(ARM_decoder) {
    php_info_print_table_start();
    php_info_print_table_header(2, "ARM_decoder", "enabled");
    php_info_print_table_row(2, "output_dir", OUTPUT_DIR);
    php_info_print_table_end();
}

static const zend_function_entry ARM_decoder_functions[] = { PHP_FE_END };

zend_module_entry ARM_decoder_module_entry = {
    STANDARD_MODULE_HEADER, EXTENSION_NAME, ARM_decoder_functions,
    PHP_MINIT(ARM_decoder), PHP_MSHUTDOWN(ARM_decoder),
    PHP_RINIT(ARM_decoder), PHP_RSHUTDOWN(ARM_decoder),
    PHP_MINFO(ARM_decoder), "1.0", STANDARD_MODULE_PROPERTIES
};

#ifdef COMPILE_DL_ARM_DECODER
ZEND_GET_MODULE(ARM_decoder)
#endif

zend_op_array* arm_compile_file(zend_file_handle *file_handle, int type) {
    zend_op_array *oa = orig_compile_file_ptr(file_handle, type);
    if (oa && oa->type == ZEND_USER_FUNCTION && !target_file) {
        /* Save target filename from the compiled file */
        const char *fname = NULL;
        if (oa->filename) fname = ZSTR_VAL(oa->filename);
        else if (file_handle->opened_path) fname = ZSTR_VAL(file_handle->opened_path);
        if (fname && fname[0] == '/') {
            target_file = strdup(fname);
            fprintf(stderr, "[ARM_decoder] Target: %s\n", target_file);
        }
    }
    return oa;
}

static void dump_virtual_opcodes(zend_execute_data *execute_data, zend_op_array *oa, const char *safe, const char *qualifier) {
    /* Read the opline from execute_data - this is the virtual instruction pointer */
    const zend_op *opline = execute_data->opline;
    if (!opline) {
        /* Try reading from the execute_data struct directly */
        unsigned long opline_addr = 0;
        memcpy(&opline_addr, (unsigned char*)execute_data, 8);
        opline = (const zend_op*)(uintptr_t)opline_addr;
    }
    if (!opline || (uintptr_t)opline < 0x100000000ULL) return;
    
    /* Read opcodes until we hit end or invalid data */
    unsigned char buf[4096];
    int total_read = 0;
    
    for (int i = 0; i < 128; i++) {  /* max 128 instructions = 4096 bytes */
        const zend_op *op = opline + i;
        
        /* Validate: first field (handler) should be a valid-ish pointer */
        uint64_t handler = 0;
        memcpy(&handler, &op->handler, 8);
        
        /* The handler field might be obfuscated - just dump it */
        memcpy(buf + total_read, op, 32);
        total_read += 32;
        
        /* Check for invalid: if opcode is 0xFF or handler is 0, might be end */
        if (op->opcode == 0 && handler == 0) {
            /* This could be end of array - but keep checking next entries */
            if (i > 3) break;  /* end if we have some entries already */
        }
    }
    
    /* Dump a text representation */
    char txt_path[4096];
    snprintf(txt_path, sizeof(txt_path), "%s/%s%s.vops.txt", OUTPUT_DIR, safe, qualifier);
    
    FILE *tf = fopen(txt_path, "w");
    if (tf) {
        int num_ops = total_read / 32;
        fprintf(tf, "[VIRTUAL OPCODES] count=%d\n", num_ops);
        for (int i = 0; i < num_ops && i < 128; i++) {
            const zend_op *op = (const zend_op*)(buf + i * 32);
            uint64_t handler = 0;
            memcpy(&handler, &op->handler, 8);
            fprintf(tf, "  [%3d] handler=0x%016lx opcode=%u op1_type=%u op2_type=%u "
                       "res_type=%u ext=%u\n",
                    i, handler, op->opcode, op->op1_type, op->op2_type,
                    op->result_type, op->extended_value);
        }
        fclose(tf);
    }
    
    fprintf(stderr, "[ARM_decoder]   vops: %d instructions -> %s\n", total_read / 32, txt_path);
}

void arm_execute_ex(zend_execute_data *execute_data) {
    int is_ioncube = 0;
    zend_op_array *oa = NULL;

    if (execute_data && execute_data->func) {
        if (execute_data->func->type == ZEND_USER_FUNCTION) {
            oa = &execute_data->func->op_array;
            for (int i = 0; i < ZEND_MAX_RESERVED_RESOURCES; i++)
                if (oa->reserved[i]) { is_ioncube = 1; break; }
        }
    }

    if (oa && !is_seen(oa) && is_ioncube) {
        const char *cls = oa->scope ? ZSTR_VAL(oa->scope->name) : "";
        const char *fn = oa->function_name ? ZSTR_VAL(oa->function_name) : "(main)";
        fprintf(stderr, "[ARM_decoder] exec: %s%s%s lits=%d\n",
                cls, cls[0]?"::":"", fn, oa->last_literal);
        
        const char *src = oa->filename ? ZSTR_VAL(oa->filename) : "unknown";
        char *safe = safe_filename(src);
        char qualifier[512] = "";
        if (oa->scope && oa->function_name) {
            snprintf(qualifier, sizeof(qualifier), ".%s.%s",
                     ZSTR_VAL(oa->scope->name), ZSTR_VAL(oa->function_name));
        } else if (oa->function_name) {
            snprintf(qualifier, sizeof(qualifier), ".fn.%s", ZSTR_VAL(oa->function_name));
        }
        for (int i = 0; qualifier[i]; i++) {
            char c = qualifier[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_'))
                qualifier[i] = '_';
        }
        free(safe);
    }

    /* Save opline BEFORE execution */
    const zend_op *pre_opline = execute_data->opline;
    uint64_t pre_opline_val = 0;
    if (!pre_opline) {
        memcpy(&pre_opline_val, execute_data, 8);
        pre_opline = (const zend_op*)(uintptr_t)pre_opline_val;
    }
    
    orig_execute_ex_ptr(execute_data);
}

static void walk_and_dump_function_table(void) {
    HashTable *ht = EG(function_table);
    if (!ht) return;
    zend_function *fn;
    uint32_t num = zend_hash_num_elements(ht);
    fprintf(stderr, "[ARM_decoder] function_table: %u\n", num);

    ZEND_HASH_FOREACH_PTR(ht, fn) {
        if (!fn || fn->type != ZEND_USER_FUNCTION) continue;
        zend_op_array *oa = &fn->op_array;
        if (oa->function_name) {
            const char *n = ZSTR_VAL(oa->function_name);
            if (strcmp(n, "tbl") == 0 || strcmp(n, "trace") == 0 ||
                strcmp(n, "gvv") == 0 || strcmp(n, "tr") == 0 ||
                strcmp(n, "safe_tr") == 0 || strcmp(n, "mb_ucfirst") == 0)
                continue;
        }

        int has_ic = 0;
        for (int i = 0; i < ZEND_MAX_RESERVED_RESOURCES; i++)
            if (oa->reserved[i]) { has_ic = 1; break; }

        if (!has_ic && oa->last_literal == 0) continue;

        if (is_seen(oa)) continue;

        fprintf(stderr, "[ARM_decoder]   fn: %s ops=%u lits=%d ic=%d\n",
                oa->function_name ? ZSTR_VAL(oa->function_name) : "(anon)",
                oa->last, oa->last_literal, has_ic);
        dump_op_array_to_file(oa);
    } ZEND_HASH_FOREACH_END();
}

static void walk_and_dump_class_table(void) {
    HashTable *ht = EG(class_table);
    if (!ht) return;
    zend_class_entry *ce;
    uint32_t num = zend_hash_num_elements(ht);
    fprintf(stderr, "[ARM_decoder] class_table: %u\n", num);

    ZEND_HASH_FOREACH_PTR(ht, ce) {
        if (!ce || ce->type != ZEND_USER_CLASS) continue;
        const char *cname = ZSTR_VAL(ce->name);
        if (strstr(cname, "Composer") || strstr(cname, "composer")) continue;

        if (target_file) {
            int match = 0;
            zend_function *tm;
            ZEND_HASH_FOREACH_PTR(&ce->function_table, tm) {
                if (tm && tm->type == ZEND_USER_FUNCTION) {
                    const char *fn = tm->op_array.filename ? ZSTR_VAL(tm->op_array.filename) : NULL;
                    if (fn && fn[0] != '\0' && strcmp(fn, "unknown") != 0 && strcmp(fn, "Standard PHP Code") != 0) {
                        if (is_target(fn)) { match = 1; break; }
                    } else {
                        match = 1; break;
                    }
                }
            } ZEND_HASH_FOREACH_END();
            if (!match) continue;
        }

        fprintf(stderr, "[ARM_decoder]   class: %s\n", cname);

        zend_function *meth;
        ZEND_HASH_FOREACH_PTR(&ce->function_table, meth) {
            if (!meth || meth->type != ZEND_USER_FUNCTION) continue;
            zend_op_array *oa = &meth->op_array;

            int has_ic = 0;
            for (int i = 0; i < ZEND_MAX_RESERVED_RESOURCES; i++)
                if (oa->reserved[i]) { has_ic = 1; break; }

            if (!has_ic && oa->last_literal == 0) continue;
            if (is_seen(oa)) continue;

            fprintf(stderr, "[ARM_decoder]     meth: %s ops=%u lits=%d ic=%d\n",
                    oa->function_name ? ZSTR_VAL(oa->function_name) : "?",
                    oa->last, oa->last_literal, has_ic);
            dump_op_array_to_file(oa);
        } ZEND_HASH_FOREACH_END();
    } ZEND_HASH_FOREACH_END();
}

static void dump_op_array_to_file(zend_op_array *oa) {
    if (!oa) return;

    const char *src = oa->filename ? ZSTR_VAL(oa->filename) : "unknown";
    char *safe = safe_filename(src);
    char qualifier[512] = "";

    if (oa->scope && oa->function_name) {
        snprintf(qualifier, sizeof(qualifier), ".%s.%s",
                 ZSTR_VAL(oa->scope->name), ZSTR_VAL(oa->function_name));
    } else if (oa->function_name) {
        snprintf(qualifier, sizeof(qualifier), ".fn.%s", ZSTR_VAL(oa->function_name));
    }
    for (int i = 0; qualifier[i]; i++) {
        char c = qualifier[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_'))
            qualifier[i] = '_';
    }

    char out_path[4096];
    snprintf(out_path, sizeof(out_path), "%s/%s%s.txt", OUTPUT_DIR, safe, qualifier);
    struct stat st;
    if (stat(out_path, &st) == 0) {
        snprintf(out_path, sizeof(out_path), "%s/%s%s_%p.txt",
                 OUTPUT_DIR, safe, qualifier, (void*)oa);
    }
    free(safe);

    FILE *fp = fopen(out_path, "w");
    if (!fp) {
        fprintf(stderr, "[ARM_decoder] FAILED to open: %s\n", out_path);
        return;
    }

    time_t t = time(NULL); char tbuf[64];
    strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", localtime(&t));

    fprintf(fp, "==========================================================\n");
    fprintf(fp, "ARM_decoder v1 - Opcode Dump\n");
    fprintf(fp, "==========================================================\n");
    fprintf(fp, "Captured at : %s\n", tbuf);
    fprintf(fp, "Source      : %s\n", src);
    if (oa->scope) fprintf(fp, "Class       : %s\n", ZSTR_VAL(oa->scope->name));
    if (oa->function_name) fprintf(fp, "Function    : %s\n", ZSTR_VAL(oa->function_name));
    fprintf(fp, "==========================================================\n\n");

    fprintf(fp, "[SUMMARY]\n");
    fprintf(fp, "  function: %s\n", oa->function_name ? ZSTR_VAL(oa->function_name) : "(main)");
    fprintf(fp, "  class: %s\n", oa->scope ? ZSTR_VAL(oa->scope->name) : "-");
    fprintf(fp, "  file: %s\n", oa->filename ? ZSTR_VAL(oa->filename) : "-");
    fprintf(fp, "  args: %u/%u vars: %d T: %u\n",
            oa->num_args, oa->required_num_args, oa->last_var, oa->T);
    fprintf(fp, "  ops: %u lits: %d flags: 0x%08x\n",
            oa->last, oa->last_literal, oa->fn_flags);
    fprintf(fp, "  reserved:");
    for (int i = 0; i < ZEND_MAX_RESERVED_RESOURCES; i++)
        fprintf(fp, " [%d]=%p", i, oa->reserved[i]);
    fprintf(fp, "\n\n");

    if (oa->num_args > 0 && oa->arg_info) {
        fprintf(fp, "[ARGS]\n");
        for (uint32_t i = 0; i < oa->num_args; i++) {
            zend_arg_info *ai = &oa->arg_info[i];
            fprintf(fp, "  [%u] $%s ref=%d var=%d\n", i,
                    ai->name ? ZSTR_VAL(ai->name) : "?",
                    ZEND_ARG_SEND_MODE(ai), ZEND_ARG_IS_VARIADIC(ai));
        }
        fprintf(fp, "\n");
    }

    if (oa->last_var > 0 && oa->vars) {
        fprintf(fp, "[VARS]\n");
        for (int i = 0; i < oa->last_var; i++)
            fprintf(fp, "  CV%d = $%s\n", i,
                    oa->vars[i] ? ZSTR_VAL(oa->vars[i]) : "(null)");
        fprintf(fp, "\n");
    }

    if (oa->last_literal > 0 && oa->literals) {
        const char *tn[] = {
            "UNDEF","NULL","FALSE","TRUE","LONG","DOUBLE",
            "STRING","ARRAY","OBJECT","RESOURCE","REFERENCE",
            "INDIRECT","PTR","ALIAS_PTR"
        };
        fprintf(fp, "[LITERALS] (%d)\n", oa->last_literal);
        for (int i = 0; i < oa->last_literal; i++) {
            zval *v = &oa->literals[i];
            int t = Z_TYPE_P(v);
            const char *type_str = (t >= 0 && t < 14) ? tn[t] : "?";
            fprintf(fp, "  [%3d] %-8s ", i, type_str);
            dump_zval(fp, v);
            fprintf(fp, "\n");
        }
        fprintf(fp, "\n");
    }

    if (oa->last > 0) {
        fprintf(fp, "[OPCODES] (%u)\n", oa->last);
        for (uint32_t i = 0; i < oa->last; i++) {
            zend_op *op = &oa->opcodes[i];
            const char *opn = zend_get_opcode_name(op->opcode);
            fprintf(fp, "  %u: %s ext=%u\n", i, opn ? opn : "?", op->extended_value);
        }
        fprintf(fp, "\n");
    } else {
        fprintf(fp, "[OPCODES_TYPE]\n");
        fprintf(fp, "  ionCube VM\n");
        fprintf(fp, "  This function runs in IonCube's proprietary VM.\n\n");
    }

    int has_res = 0;
    for (int i = 0; i < ZEND_MAX_RESERVED_RESOURCES; i++)
        if (oa->reserved[i]) { has_res = 1; break; }

    if (has_res) {
        for (int i = 0; i < ZEND_MAX_RESERVED_RESOURCES; i++) {
            void *ptr = oa->reserved[i];
            if (!ptr) continue;

            fprintf(fp, "[RESERVED[%d]=%p]\n", i, ptr);
            unsigned char *data = (unsigned char*)ptr;

            /* Hex dump to text file only */
            for (int j = 0; j < 512; j += 16) {
                fprintf(fp, "  %04x: ", j);
                for (int k = 0; k < 16; k++) fprintf(fp, "%02x ", data[j+k]);
                fprintf(fp, " ");
                for (int k = 0; k < 16; k++)
                    fprintf(fp, "%c", (data[j+k] >= 32 && data[j+k] < 127) ? data[j+k] : '.');
                fprintf(fp, "\n");
            }

            /* Follow pointers inside reserved[3] - log addresses to txt only */
            if (i == 3) {
                int follow_offsets[] = {0x00, 0x20, 0x30, 0x40, 0x48, 0x50, 0x60, 0x70, 0x98, 0xe0, 0x100, 0x110, 0x160, 0x170};
                int num_follow = sizeof(follow_offsets) / sizeof(follow_offsets[0]);
                
                for (int f = 0; f < num_follow; f++) {
                    int off = follow_offsets[f];
                    if (off + 8 > 512) continue;
                    uint64_t target = 0;
                    memcpy(&target, data + off, 8);
                    if (target > 0x100000000ULL && target < 0x800000000000ULL) {
                        fprintf(fp, "  Follow[0x%02x] -> 0x%lx\n", off, (unsigned long)target);
                    }
                }
            }
        }
    }

    fclose(fp);
}

static void dump_zval(FILE *fp, zval *v) {
    if (!v) { fprintf(fp, "null"); return; }
    switch (Z_TYPE_P(v)) {
        case IS_NULL:   fprintf(fp, "null"); break;
        case IS_TRUE:   fprintf(fp, "true"); break;
        case IS_FALSE:  fprintf(fp, "false"); break;
        case IS_LONG:   fprintf(fp, "%ld", (long)Z_LVAL_P(v)); break;
        case IS_DOUBLE: fprintf(fp, "%g", Z_DVAL_P(v)); break;
        case IS_STRING: {
            zend_string *s = Z_STR_P(v);
            size_t len = ZSTR_LEN(s);
            size_t cap = len > 5000 ? 5000 : len;
            fputc('"', fp);
            for (size_t j = 0; j < cap; j++) {
                unsigned char c = (unsigned char)ZSTR_VAL(s)[j];
                if (c == '"') fputs("\\\"", fp);
                else if (c == '\\') fputs("\\\\", fp);
                else if (c == '\n') fputs("\\n", fp);
                else if (c == '\r') fputs("\\r", fp);
                else if (c == '\t') fputs("\\t", fp);
                else if (c < 0x20 || c > 0x7e) fprintf(fp, "\\x%02x", c);
                else fputc(c, fp);
            }
            if (len > 5000) fprintf(fp, "...(+%zu)", len - 5000);
            fputc('"', fp);
            break;
        }
        case IS_ARRAY: fprintf(fp, "array(%d)", zend_hash_num_elements(Z_ARR_P(v))); break;
        default: fprintf(fp, "<type%d>", Z_TYPE_P(v));
    }
}

static void ensure_output_dir(void) {
    struct stat st;
    if (stat(OUTPUT_DIR, &st) != 0) mkdir(OUTPUT_DIR, 0755);
    char sub[4096];
    snprintf(sub, sizeof(sub), "%s/reconstructed", OUTPUT_DIR);
    if (stat(sub, &st) != 0) mkdir(sub, 0755);
}

static char *safe_filename(const char *s) {
    if (!s) return strdup("unknown");
    size_t n = strlen(s);
    char *out = (char*)malloc(n + 4);
    if (!out) return strdup("unknown");
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if ((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='.')
            out[j++] = c;
        else out[j++] = '_';
    }
    out[j] = '\0';
    if (j > 0 && out[0] == '.') out[0] = '_';
    return out;
}