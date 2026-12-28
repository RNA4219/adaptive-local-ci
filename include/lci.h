#ifndef LCI_H
#define LCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LCI_VERSION "1.1.0"
#define LCI_POLICY_VERSION "lci-policy-v1.1"
#define LCI_ARENA_CANARY 0x4C43494152454E41ULL

/* Deterministic Exit Codes (Section 21 & docs/INTERFACE_CONTRACTS.md) */
typedef enum {
    LCI_EXIT_OK = 0,
    LCI_EXIT_VERIFICATION_FAILED = 1,
    LCI_EXIT_GATE_OR_AUDIT_VIOLATION = 2,
    LCI_EXIT_BLOCKED_OR_UNTRUSTED = 3,
    LCI_EXIT_STALE_OR_TOCTOU_DRIFT = 4,
    LCI_EXIT_USAGE_OR_CONFIG_ERROR = 5
} lci_exit_code_t;

/* 9 Canonical Evidence Gate States (Section 18) */
typedef enum {
    LCI_STATUS_PASSED = 0,
    LCI_STATUS_FAILED,
    LCI_STATUS_SKIPPED,
    LCI_STATUS_CACHED,
    LCI_STATUS_CANCELLED,
    LCI_STATUS_TIMED_OUT,
    LCI_STATUS_UNKNOWN,
    LCI_STATUS_BLOCKED,
    LCI_STATUS_UNSUPPORTED
} lci_status_t;

/* 5 Execution Modes (Section 19) */
typedef enum {
    LCI_MODE_ADAPTIVE = 0,
    LCI_MODE_FAST,
    LCI_MODE_FULL,
    LCI_MODE_AUDIT,
    LCI_MODE_PLAN_ONLY
} lci_mode_t;

/* 9 Selection Strategies (Section 11.2) */
typedef enum {
    LCI_STRAT_HYBRID_ADAPTIVE = 0,
    LCI_STRAT_FIXED_RULES,
    LCI_STRAT_PATH_FILTER,
    LCI_STRAT_DEPENDENCY_CLOSURE,
    LCI_STRAT_SAFE_RTS,
    LCI_STRAT_SAFE_RTS_HISTORY,
    LCI_STRAT_PROBABILISTIC_PRIORITY,
    LCI_STRAT_PREDICTIVE_PTS_OPTIN,
    LCI_STRAT_RESOURCE_ADAPTIVE
} lci_strategy_t;

/* 3 Dependency Confidence Tiers (Section 10) */
typedef enum {
    LCI_CONF_KNOWN = 0,
    LCI_CONF_ESTIMATED = 1,
    LCI_CONF_UNKNOWN = 2
} lci_confidence_t;

/* Cache Policies (Section 16) */
typedef enum {
    LCI_CACHE_HERMETIC = 0,
    LCI_CACHE_CONDITIONAL_TTL = 1,
    LCI_CACHE_NEVER = 2
} lci_cache_policy_t;

/* --- 0. Safe Memory Arena, Dynamic Buffer, Crypto, JSON & OS Kernel (core_base.c) --- */
typedef struct lci_arena_block {
    uint64_t canary;
    struct lci_arena_block *next;
    size_t capacity;
    size_t used;
    uint8_t data[];
} lci_arena_block_t;

typedef struct {
    lci_arena_block_t *head;
    size_t default_block_size;
    size_t total_allocated;
    size_t peak_allocated;
} lci_arena_t;

void lci_arena_init(lci_arena_t *a, size_t block_size);
void *lci_arena_alloc(lci_arena_t *a, size_t size);
char *lci_arena_strdup(lci_arena_t *a, const char *s);
char *lci_arena_strndup(lci_arena_t *a, const char *s, size_t n);
bool lci_arena_check_integrity(const lci_arena_t *a);
void lci_arena_destroy(lci_arena_t *a);

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} lci_buf_t;

void lci_buf_init(lci_buf_t *b, size_t initial_cap);
void lci_buf_free(lci_buf_t *b);
void lci_buf_clear(lci_buf_t *b);
void lci_buf_append_bytes(lci_buf_t *b, const void *src, size_t n);
void lci_buf_append_str(lci_buf_t *b, const char *s);
void lci_buf_append_char(lci_buf_t *b, char c);
#if defined(__MINGW32__) && !defined(__clang__)
#define LCI_FMT_ATTR(a, b) __attribute__((format(gnu_printf, a, b)))
#elif defined(__GNUC__) || defined(__clang__)
#define LCI_FMT_ATTR(a, b) __attribute__((format(printf, a, b)))
#else
#define LCI_FMT_ATTR(a, b)
#endif
LCI_FMT_ATTR(2, 3)
void lci_buf_append_fmt(lci_buf_t *b, const char *fmt, ...);
void lci_buf_append_json_str(lci_buf_t *b, const char *s);

/* FIPS 180-4 SHA-256 & IEEE CRC32 */
typedef struct {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t buffer[64];
} lci_sha256_ctx_t;

void lci_sha256_init(lci_sha256_ctx_t *ctx);
void lci_sha256_update(lci_sha256_ctx_t *ctx, const void *data, size_t len);
void lci_sha256_final(lci_sha256_ctx_t *ctx, uint8_t out_digest[32]);
void lci_sha256_to_hex(const uint8_t digest[32], char out_hex[65]);
void lci_sha256_bytes_hex(const void *data, size_t len, char out_hex[65]);
bool lci_sha256_file_hex(const char *path, char out_hex[65], uint64_t *out_size);
uint32_t lci_crc32(const void *data, size_t len);
uint64_t lci_fnv1a_str(const char *s);

typedef struct {
    size_t *buckets;   /* SIZE_MAX = empty, else index */
    size_t bucket_cap; /* power of two */
} lci_id_index_t;

/* Arena-allocated JSON DOM */
typedef enum {
    LCI_JSON_NULL = 0,
    LCI_JSON_BOOL,
    LCI_JSON_NUMBER,
    LCI_JSON_STRING,
    LCI_JSON_ARRAY,
    LCI_JSON_OBJECT
} lci_json_type_t;

typedef struct lci_json_val lci_json_val_t;

typedef struct {
    const char *key;
    lci_json_val_t *val;
} lci_json_kv_t;

struct lci_json_val {
    lci_json_type_t type;
    union {
        bool b;
        double num;
        const char *str;
        struct {
            lci_json_val_t **items;
            size_t count;
        } arr;
        struct {
            lci_json_kv_t *pairs;
            size_t count;
        } obj;
    } u;
};

lci_json_val_t *lci_json_parse(lci_arena_t *a, const char *text, size_t len, const char **err_out);
lci_json_val_t *lci_json_obj_get(const lci_json_val_t *obj, const char *key);
const char *lci_json_obj_str(const lci_json_val_t *obj, const char *key, const char *def_val);
int64_t lci_json_obj_int(const lci_json_val_t *obj, const char *key, int64_t def_val);
bool lci_json_obj_bool(const lci_json_val_t *obj, const char *key, bool def_val);

/* OS & Filesystem Primitives */
typedef struct {
    char os_name[16];
    char arch_name[16];
    int cpu_cores;
    uint64_t total_ram_mb;
    uint64_t avail_ram_mb;
    uint64_t free_disk_mb;
    double self_peak_ram_mb;
} lci_host_info_t;

double lci_now_ms(void);
int64_t lci_epoch_sec(void);
uint64_t lci_epoch_ms(void);
void lci_query_host_info(const char *disk_probe_path, lci_host_info_t *out);
bool lci_mkdir_p(const char *dir_path);
bool lci_file_exists(const char *path);
bool lci_dir_exists(const char *path);
FILE *lci_fopen_utf8(const char *path, const char *mode);
uint64_t lci_dir_total_bytes(const char *dir_path, size_t *out_file_count);
char *lci_read_file_arena(lci_arena_t *a, const char *path, size_t *out_len);
bool lci_atomic_write_file(const char *path, const void *data, size_t len);
bool lci_atomic_write_file_ex(const char *path, const void *data, size_t len, bool write_through);
bool lci_is_secret_env_name(const char *name);
void lci_normalize_rel_path(char *p);

typedef struct {
    void *os_handle;
    char lock_path[512];
    bool locked;
} lci_file_lock_t;

bool lci_lock_acquire(lci_file_lock_t *lk, const char *lock_path, uint32_t timeout_ms);
void lci_lock_release(lci_file_lock_t *lk);

const char *lci_status_str(lci_status_t st);
lci_status_t lci_status_from_str(const char *s);
const char *lci_mode_str(lci_mode_t m);
const char *lci_strategy_str(lci_strategy_t s);
bool lci_strategy_from_str(const char *s, lci_strategy_t *out);
const char *lci_confidence_str(lci_confidence_t c);

/* --- 1. Project Analyzer Model (project_analyzer.c) --- */
typedef struct {
    int max_parallel_jobs;
    uint64_t max_ram_mb;
    uint64_t min_free_disk_mb;
    uint64_t max_cache_mb;
    uint64_t max_journal_mb;
    uint32_t default_timeout_ms;
} lci_budgets_t;

typedef struct {
    const char *id;
    const char *path;
    const char *language;
    const char **deps;
    size_t dep_count;
    const char **inferred_deps;
    size_t inferred_dep_count;
    lci_confidence_t dep_confidence;
    bool has_unknown_dynamic_deps;
    const char **lockfiles;
    size_t lockfile_count;
    const char **build_files;
    size_t build_file_count;
    char tree_sha256[65];
    bool tree_hash_ready;
    char lockfiles_sha256[65];
    char build_files_sha256[65];
    bool meta_hashes_ready;
} lci_module_t;

typedef struct {
    const char *id;
    const char *module_id;
    const char *category;
    const char *command;
    const char *workdir;
    const char **deps;
    size_t dep_count;
    bool mandatory;
    int tier;
    lci_cache_policy_t cache_policy;
    uint32_t ttl_seconds;
    const char *exclusive_resource;
    const char **supported_os;
    size_t supported_os_count;
    const char **supported_arch;
    size_t supported_arch_count;
    uint32_t est_ms;
    uint32_t est_ram_mb;
    uint32_t timeout_ms_override;
    const char **env_inputs;
    size_t env_input_count;
    int resolved_mod_idx;
    int *resolved_dep_indices;
} lci_task_def_t;

typedef struct {
    const char *project_name;
    char repo_root[512];
    char git_dir[512];
    char git_common_dir[512];
    char state_local_dir[512];
    char state_shared_dir[512];
    char config_path[512];
    bool has_git;
    bool is_worktree;
    bool config_loaded_from_file;
    bool explicit_config_requested;
    bool trusted;
    lci_budgets_t budgets;
    const char **global_invalidate_paths;
    size_t global_invalidate_count;
    lci_module_t *modules;
    size_t module_count;
    lci_task_def_t *tasks;
    size_t task_count;
    lci_id_index_t mod_index;
    lci_id_index_t task_index;
    const char **detected_languages;
    size_t detected_language_count;
    const char **advisories;
    size_t advisory_count;
    char toolchain_fingerprint[128];
} lci_project_t;

bool lci_project_discover_paths(const char *repo_arg, const char *config_arg, const char *shared_arg, lci_project_t *proj);
bool lci_project_load_or_analyze(lci_arena_t *a, lci_project_t *proj, bool allow_auto_detect, char *err_buf, size_t err_cap);
bool lci_project_write_init_config(const lci_project_t *proj, bool mark_trusted, bool force, char *err_buf, size_t err_cap);
int lci_project_find_module(const lci_project_t *proj, const char *mod_id);
int lci_project_find_task(const lci_project_t *proj, const char *task_id);
void lci_project_compute_module_hash(lci_arena_t *a, lci_project_t *proj, size_t mod_idx);
void lci_project_compute_module_hashes_parallel(const lci_host_info_t *host, lci_project_t *proj, const bool *need_mods);
void lci_project_compute_module_hashes_fresh_parallel(const lci_host_info_t *host, const lci_project_t *proj, const bool *need_mods, char (*out_hashes)[65]);

/* --- 2. Change Detector Model (change_detector.c) --- */
typedef struct {
    const char *path;
    const char *old_path;
    const char *source_state; /* staged, unstaged, untracked, commit_range */
    const char *op_kind;      /* added, modified, deleted, renamed */
    const char *change_class; /* source, test, dependency_lock, build_config, ci_config, test_config, toolchain */
    char content_sha256[65];
} lci_file_change_t;

typedef struct {
    char base_ref[128];
    char head_sha[65];
    char main_sha[65];
    char merge_base_sha[65];
    bool merge_base_drift;
    size_t total_files_indexed;
    size_t staged_count;
    size_t unstaged_count;
    size_t untracked_count;
    size_t range_count;
    bool global_invalidation;
    const char *global_reason;
    bool env_or_toolchain_changed;
    bool used_native_index_fastpath;
    lci_file_change_t *changes;
    size_t change_count;
    char pre_run_snapshot_sha256[65];
} lci_delta_t;

bool lci_detect_changes(lci_arena_t *a, lci_project_t *proj, const char *base_ref, const char *range_ref, lci_delta_t *out);
void lci_commit_change_baseline(const lci_project_t *proj);
void lci_compute_active_input_snapshot(lci_arena_t *a, const lci_project_t *proj, const lci_delta_t *delta, const bool *active_modules, char out_sha256[65]);
void lci_compute_active_input_snapshot_ex(
    lci_arena_t *a,
    const lci_host_info_t *host,
    lci_project_t *proj,
    const lci_delta_t *delta,
    const bool *active_modules,
    bool force_disk_rehash,
    char out_sha256[65]
);

/* --- 3. Journal & Cache Model (journal_and_cache.c) --- */
typedef struct {
    const char *task_id;
    uint32_t runs;
    uint32_t failures;
    uint64_t ring_64;
    double ewma_wall_ms;
    double ewma_cpu_ms;
    double max_ram_mb;
    int64_t last_epoch_s;
    char last_head_sha[65];
    char last_input_hash[65];
    uint32_t same_hash_flips;
    uint32_t consecutive_failures;
    bool flaky_candidate;
    const char *last_failure_reason;
} lci_task_hist_t;

typedef struct {
    lci_task_hist_t *entries;
    size_t count;
    lci_id_index_t hist_index;
    uint32_t compacted_runs;
    uint32_t segments_folded_now;
    char last_journal_head_sha[65];
    int64_t last_journal_epoch_s;
    const char *freshness_state; /* fresh, cold_empty, stale_commit_drift, stale_age */
} lci_journal_t;

bool lci_journal_load(lci_arena_t *a, const lci_project_t *proj, const char *current_head_sha, lci_journal_t *out);
const lci_task_hist_t *lci_journal_find(const lci_journal_t *j, const char *task_id);

/* Forward declare plan structs for Listener & Cache */
typedef struct {
    size_t task_idx;
    const lci_task_def_t *def;
    bool selected;
    bool directly_changed;
    bool new_or_modified_test;
    lci_status_t status;
    int64_t priority_score;
    uint64_t bottom_level_ms;
    lci_confidence_t impact_confidence;
    const char *selection_reason;
    const char *omission_reason;
    const char *dep_chain_desc;
    const char *non_guaranteed_scope;
    const char *effective_command;
    const char *sub_package_filter;
    size_t observed_file_count;
    char task_input_hash[65];
    char cache_key[65];
    double wall_ms;
    double cpu_ms;
    double peak_ram_mb;
    int exit_code;
    bool flaky_candidate;
    bool flaky_retried;
    const char *failure_reason;
    const char *output_tail;
} lci_plan_item_t;

typedef struct {
    lci_mode_t mode;
    lci_strategy_t strategy;
    const char *strategy_used_label;
    const char *optimality_class;
    bool allow_unsound_pts;
    bool sub_package_tests;
    bool trace_deps;
    bool use_cache;
    bool skip_key_hash;
    bool read_only_cache;
    bool fail_fast;
    int requested_jobs;
    uint32_t timeout_override_ms;
    bool has_cycle;
    bool unknown_escalation;
    bool disk_breaker_tripped;
    bool toctou_drift_detected;
    uint64_t critical_path_ms;
    double first_failure_ms;
    bool has_first_failure;
    bool *affected_modules_known;
    bool *affected_modules_estimated;
    bool *active_modules;
    lci_plan_item_t *items;
    size_t item_count;
    size_t *topo_order;
    size_t selected_count;
    size_t omitted_count;
    /* Phase timings */
    double change_detect_ms;
    double impact_and_select_ms;
    double dag_plan_ms;
    double execution_wall_ms;
    double journal_commit_ms;
    double total_wall_ms;
} lci_plan_t;

void lci_cache_compute_key(lci_arena_t *a, lci_project_t *proj, const lci_host_info_t *host, size_t task_idx, const char *dep_keys_joined, char out_input_hash[65], char out_cache_key[65]);
bool lci_cache_lookup(const lci_project_t *proj, const char *cache_key, uint32_t ttl_seconds, double *out_saved_ms);
bool lci_cache_lookup_ex(const lci_project_t *proj, const char *cache_key, uint32_t ttl_seconds, bool allow_touch, double *out_saved_ms);
void lci_cache_lookup_batch_parallel(
    const lci_host_info_t *host,
    const lci_project_t *proj,
    const size_t *cand_task_indices,
    size_t cand_count,
    bool allow_touch,
    lci_plan_t *plan
);
bool lci_cache_store(const lci_project_t *proj, const char *task_id, const char *cache_key, double saved_wall_ms);
bool lci_cache_store_ex(const lci_project_t *proj, const char *task_id, const char *cache_key, double saved_wall_ms, bool defer_budget_check);
void lci_cache_store_batch_parallel(
    const lci_host_info_t *host,
    const lci_project_t *proj,
    const lci_plan_t *plan
);
void lci_cache_enforce_budget(const lci_project_t *proj);

typedef struct {
    uint64_t cat1_engine_binary_bytes;
    uint64_t cat4_target_artifacts_bytes;
    uint64_t cat5_cache_bytes;
    uint64_t cat5_journal_bytes;
    uint64_t cat5_index_and_runs_bytes;
    size_t vrc_entry_count;
    size_t journal_segment_count;
    uint64_t total_saved_ms;
    size_t corrupted_purged;
    size_t evicted_count;
    uint64_t reclaimed_bytes;
    double gc_wall_ms;
} lci_storage_stats_t;

void lci_storage_collect_stats(const lci_project_t *proj, const char *self_exe_path, lci_storage_stats_t *out);
bool lci_cache_verify_integrity(const lci_project_t *proj, bool repair, lci_storage_stats_t *out);
bool lci_storage_run_gc(lci_arena_t *a, const lci_project_t *proj, uint64_t max_cache_mb, uint64_t max_journal_mb, bool aggressive, lci_storage_stats_t *out);
bool lci_listener_commit_run(lci_arena_t *a, const lci_project_t *proj, const lci_delta_t *delta, const lci_plan_t *plan);

/* --- 4. Impact, Selector, DAG Planner, Resource Scheduler, and Runner --- */
bool lci_build_plan(
    lci_arena_t *a,
    lci_project_t *proj,
    const lci_host_info_t *host,
    const lci_delta_t *delta,
    const lci_journal_t *journal,
    lci_mode_t mode,
    lci_strategy_t strat,
    bool use_cache,
    bool allow_unsound_pts,
    lci_plan_t *plan
);

bool lci_dag_and_schedule_prepare(
    lci_arena_t *a,
    const lci_project_t *proj,
    const lci_host_info_t *host,
    lci_plan_t *plan,
    int *out_effective_jobs
);

lci_exit_code_t lci_runner_execute(
    lci_arena_t *a,
    lci_project_t *proj,
    const lci_host_info_t *host,
    const lci_delta_t *delta,
    lci_plan_t *plan,
    int effective_jobs
);

#endif /* LCI_H */
