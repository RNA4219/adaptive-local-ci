#include "lci.h"

#include <string.h>

typedef struct {
    size_t *items;
    size_t count;
    size_t cap;
} lci_dag_adj_t;

static void lci_dag_adj_push(lci_arena_t *a, lci_dag_adj_t *list, size_t val, bool *added) {
    for (size_t i = 0; i < list->count; i++) {
        if (list->items[i] == val) {
            *added = false;
            return;
        }
    }
    if (list->count == list->cap) {
        size_t new_cap = (list->cap == 0) ? 4 : (list->cap * 2);
        size_t *new_items = lci_arena_alloc(a, new_cap * sizeof(size_t));
        if (!new_items) {
            *added = false;
            return;
        }
        if (list->count > 0 && list->items) {
            memcpy(new_items, list->items, list->count * sizeof(size_t));
        }
        list->items = new_items;
        list->cap = new_cap;
    }
    list->items[list->count++] = val;
    *added = true;
}

static bool lci_heap_higher(const lci_project_t *proj, const lci_plan_t *plan, size_t a_idx, size_t b_idx) {
    int64_t pa = plan->items[a_idx].priority_score;
    int64_t pb = plan->items[b_idx].priority_score;
    if (pa != pb) {
        return pa > pb;
    }
    const char *ida = proj->tasks[a_idx].id ? proj->tasks[a_idx].id : "";
    const char *idb = proj->tasks[b_idx].id ? proj->tasks[b_idx].id : "";
    return strcmp(ida, idb) < 0;
}

static void lci_heap_push(const lci_project_t *proj, const lci_plan_t *plan, size_t *heap, size_t *heap_len, size_t val) {
    size_t idx = (*heap_len)++;
    heap[idx] = val;
    while (idx > 0) {
        size_t parent = (idx - 1) / 2;
        if (lci_heap_higher(proj, plan, heap[idx], heap[parent])) {
            size_t tmp = heap[idx];
            heap[idx] = heap[parent];
            heap[parent] = tmp;
            idx = parent;
        } else {
            break;
        }
    }
}

static size_t lci_heap_pop(const lci_project_t *proj, const lci_plan_t *plan, size_t *heap, size_t *heap_len) {
    size_t top = heap[0];
    size_t last = heap[--(*heap_len)];
    if (*heap_len > 0) {
        heap[0] = last;
        size_t idx = 0;
        for (;;) {
            size_t left = idx * 2 + 1;
            size_t right = idx * 2 + 2;
            size_t best = idx;
            if (left < *heap_len && lci_heap_higher(proj, plan, heap[left], heap[best])) {
                best = left;
            }
            if (right < *heap_len && lci_heap_higher(proj, plan, heap[right], heap[best])) {
                best = right;
            }
            if (best == idx) break;
            size_t tmp = heap[idx];
            heap[idx] = heap[best];
            heap[best] = tmp;
            idx = best;
        }
    }
    return top;
}

bool lci_dag_and_schedule_prepare(
    lci_arena_t *a,
    const lci_project_t *proj,
    const lci_host_info_t *host,
    lci_plan_t *plan,
    int *out_effective_jobs
) {
    if (!a || !proj || !host || !plan || !out_effective_jobs) return false;

    double t0 = lci_now_ms();
    *out_effective_jobs = 1;
    plan->has_cycle = false;
    plan->critical_path_ms = 0;

    /* 0. Unconditional Full-Project Module & Task Cycle Validation (even when 0 tasks selected) */
    if (proj->module_count > 0) {
        size_t mn = proj->module_count;
        lci_dag_adj_t *m_adj = lci_arena_alloc(a, mn * sizeof(lci_dag_adj_t));
        size_t *m_deg = lci_arena_alloc(a, mn * sizeof(size_t));
        size_t *m_q = lci_arena_alloc(a, mn * sizeof(size_t));
        if (!m_adj || !m_deg || !m_q) return false;
        memset(m_adj, 0, mn * sizeof(lci_dag_adj_t));
        memset(m_deg, 0, mn * sizeof(size_t));
        for (size_t v = 0; v < mn; v++) {
            for (size_t d = 0; d < proj->modules[v].dep_count; d++) {
                int u = lci_project_find_module(proj, proj->modules[v].deps[d]);
                if (u >= 0 && (size_t)u < mn) {
                    if ((size_t)u == v) {
                        plan->has_cycle = true;
                        plan->dag_plan_ms = lci_now_ms() - t0;
                        return false;
                    }
                    bool added = false;
                    lci_dag_adj_push(a, &m_adj[u], v, &added);
                    if (added) m_deg[v]++;
                }
            }
        }
        size_t qh = 0, qt = 0;
        for (size_t i = 0; i < mn; i++) if (m_deg[i] == 0) m_q[qt++] = i;
        while (qh < qt) {
            size_t u = m_q[qh++];
            for (size_t k = 0; k < m_adj[u].count; k++) {
                size_t v = m_adj[u].items[k];
                if (--m_deg[v] == 0) m_q[qt++] = v;
            }
        }
        if (qt < mn) {
            plan->has_cycle = true;
            plan->dag_plan_ms = lci_now_ms() - t0;
            return false;
        }
    }
    if (proj->task_count > 0) {
        size_t tn = proj->task_count;
        lci_dag_adj_t *t_adj = lci_arena_alloc(a, tn * sizeof(lci_dag_adj_t));
        size_t *t_deg = lci_arena_alloc(a, tn * sizeof(size_t));
        size_t *t_q = lci_arena_alloc(a, tn * sizeof(size_t));
        if (!t_adj || !t_deg || !t_q) return false;
        memset(t_adj, 0, tn * sizeof(lci_dag_adj_t));
        memset(t_deg, 0, tn * sizeof(size_t));
        for (size_t v = 0; v < tn; v++) {
            const lci_task_def_t *tv = &proj->tasks[v];
            for (size_t d = 0; d < tv->dep_count; d++) {
                int u = tv->resolved_dep_indices ? tv->resolved_dep_indices[d] : lci_project_find_task(proj, tv->deps[d]);
                if (u >= 0 && (size_t)u < tn) {
                    if ((size_t)u == v) {
                        plan->has_cycle = true;
                        plan->dag_plan_ms = lci_now_ms() - t0;
                        return false;
                    }
                    bool added = false;
                    lci_dag_adj_push(a, &t_adj[u], v, &added);
                    if (added) t_deg[v]++;
                }
            }
        }
        size_t qh = 0, qt = 0;
        for (size_t i = 0; i < tn; i++) if (t_deg[i] == 0) t_q[qt++] = i;
        while (qh < qt) {
            size_t u = t_q[qh++];
            for (size_t k = 0; k < t_adj[u].count; k++) {
                size_t v = t_adj[u].items[k];
                if (--t_deg[v] == 0) t_q[qt++] = v;
            }
        }
        if (qt < tn) {
            plan->has_cycle = true;
            plan->dag_plan_ms = lci_now_ms() - t0;
            return false;
        }
    }

    size_t n = plan->item_count;
    size_t n_alloc = (n > 0) ? n : 1;

    lci_dag_adj_t *dependents = lci_arena_alloc(a, n_alloc * sizeof(lci_dag_adj_t));
    size_t *in_deg = lci_arena_alloc(a, n_alloc * sizeof(size_t));
    size_t *in_deg_init = lci_arena_alloc(a, n_alloc * sizeof(size_t));
    size_t *tmp_order = lci_arena_alloc(a, n_alloc * sizeof(size_t));
    size_t *heap = lci_arena_alloc(a, n_alloc * sizeof(size_t));
    if (!dependents || !in_deg || !in_deg_init || !tmp_order || !heap) return false;

    memset(dependents, 0, n_alloc * sizeof(lci_dag_adj_t));
    memset(in_deg, 0, n_alloc * sizeof(size_t));
    memset(in_deg_init, 0, n_alloc * sizeof(size_t));

    size_t sel_count = 0;
    for (size_t v = 0; v < n; v++) {
        if (!plan->items[v].selected) continue;
        sel_count++;
        const lci_task_def_t *def = &proj->tasks[v];
        for (size_t d = 0; d < def->dep_count; d++) {
            int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
            if (u >= 0 && (size_t)u < n && plan->items[u].selected) {
                if ((size_t)u == v) {
                    plan->has_cycle = true;
                    plan->dag_plan_ms = lci_now_ms() - t0;
                    return false;
                }
                bool added = false;
                lci_dag_adj_push(a, &dependents[u], v, &added);
                if (added) {
                    in_deg_init[v]++;
                }
            }
        }
    }
    plan->selected_count = sel_count;

    if (sel_count > 0) {
        /* 1. Initial Kahn pass for cycle detection and topological order for bottom-level CP */
        memcpy(in_deg, in_deg_init, n_alloc * sizeof(size_t));
        size_t qh = 0, qt = 0;
        for (size_t i = 0; i < n; i++) {
            if (plan->items[i].selected && in_deg[i] == 0) {
                tmp_order[qt++] = i;
            }
        }
        while (qh < qt) {
            size_t u = tmp_order[qh++];
            for (size_t k = 0; k < dependents[u].count; k++) {
                size_t v = dependents[u].items[k];
                if (in_deg[v] > 0) {
                    in_deg[v]--;
                    if (in_deg[v] == 0) {
                        tmp_order[qt++] = v;
                    }
                }
            }
        }
        if (qt < sel_count) {
            plan->has_cycle = true;
            plan->dag_plan_ms = lci_now_ms() - t0;
            return false;
        }

        /* 2. Compute 64-bit bottom-level critical path and add (bottom_level_ms * 100 / 1000) to priority_score */
        const uint64_t w_cp = 100ULL;
        uint64_t max_cp = 0;
        for (size_t idx = qt; idx > 0; idx--) {
            size_t u = tmp_order[idx - 1];
            uint64_t max_dep_bl = 0;
            for (size_t k = 0; k < dependents[u].count; k++) {
                size_t v = dependents[u].items[k];
                if (plan->items[v].bottom_level_ms > max_dep_bl) {
                    max_dep_bl = plan->items[v].bottom_level_ms;
                }
            }
            uint64_t est = proj->tasks[u].est_ms > 0 ? (uint64_t)proj->tasks[u].est_ms : 1ULL;
            uint64_t bl = est + max_dep_bl;
            plan->items[u].bottom_level_ms = bl;
            plan->items[u].priority_score += (int64_t)((bl * w_cp) / 1000ULL);
            if (bl > max_cp) {
                max_cp = bl;
            }
        }
        plan->critical_path_ms = max_cp;

        /* 3. Kahn's algorithm with max-heap on (priority_score, -lex_id) */
        memcpy(in_deg, in_deg_init, n_alloc * sizeof(size_t));
        size_t heap_len = 0;
        for (size_t i = 0; i < n; i++) {
            if (plan->items[i].selected && in_deg[i] == 0) {
                lci_heap_push(proj, plan, heap, &heap_len, i);
            }
        }

        size_t ordered = 0;
        while (heap_len > 0) {
            size_t u = lci_heap_pop(proj, plan, heap, &heap_len);
            plan->topo_order[ordered++] = u;
            for (size_t k = 0; k < dependents[u].count; k++) {
                size_t v = dependents[u].items[k];
                if (in_deg[v] > 0) {
                    in_deg[v]--;
                    if (in_deg[v] == 0) {
                        lci_heap_push(proj, plan, heap, &heap_len, v);
                    }
                }
            }
        }
        if (ordered < sel_count) {
            plan->has_cycle = true;
            plan->dag_plan_ms = lci_now_ms() - t0;
            return false;
        }
    }

    /* 4. Low-Disk Circuit Breaker */
    if (proj->budgets.min_free_disk_mb > 0 &&
        host->free_disk_mb < proj->budgets.min_free_disk_mb) {
        lci_storage_stats_t st;
        memset(&st, 0, sizeof(st));
        lci_storage_run_gc(
            a,
            proj,
            proj->budgets.max_cache_mb / 2,
            proj->budgets.max_journal_mb / 2,
            false,
            &st
        );
        lci_host_info_t refreshed;
        memset(&refreshed, 0, sizeof(refreshed));
        lci_query_host_info(proj->repo_root[0] ? proj->repo_root : ".", &refreshed);
        if (refreshed.free_disk_mb < proj->budgets.min_free_disk_mb) {
            plan->disk_breaker_tripped = true;
            for (size_t i = 0; i < n; i++) {
                if (plan->items[i].selected && plan->items[i].status != LCI_STATUS_CACHED) {
                    plan->items[i].status = LCI_STATUS_BLOCKED;
                    plan->items[i].failure_reason = "insufficient_disk_budget";
                }
            }
            *out_effective_jobs = 1;
            plan->dag_plan_ms = lci_now_ms() - t0;
            return true;
        }
    }

    /* 5. Resource-Aware Concurrency (out_effective_jobs) */
    int base_jobs = 1;
    if (plan->requested_jobs > 0) {
        base_jobs = plan->requested_jobs;
    } else if (proj->budgets.max_parallel_jobs > 0) {
        base_jobs = proj->budgets.max_parallel_jobs;
    } else {
        base_jobs = (host->cpu_cores > 1) ? (host->cpu_cores - 1) : 1;
    }
    if (base_jobs < 1) base_jobs = 1;

    uint64_t min_task_ram = UINT64_MAX;
    for (size_t i = 0; i < n; i++) {
        if (plan->items[i].selected && plan->items[i].status != LCI_STATUS_CACHED) {
            uint64_t r = proj->tasks[i].est_ram_mb > 0 ? proj->tasks[i].est_ram_mb : 32;
            if (r < min_task_ram) min_task_ram = r;
        }
    }
    if (min_task_ram == UINT64_MAX || min_task_ram == 0) min_task_ram = 32;

    uint64_t ram_cap = proj->budgets.max_ram_mb;
    if (host->avail_ram_mb > 0 && (ram_cap == 0 || host->avail_ram_mb < ram_cap)) {
        ram_cap = host->avail_ram_mb;
    }
    if (ram_cap > 0) {
        /* Cap global slot count by lightest runnable task; runner dynamically enforces exact per-task RAM admission */
        uint64_t ram_jobs = ram_cap / min_task_ram;
        if (ram_jobs < 1) ram_jobs = 1;
        if ((uint64_t)base_jobs > ram_jobs) {
            base_jobs = (int)ram_jobs;
        }
    }
    if (base_jobs < 1) base_jobs = 1;

    *out_effective_jobs = base_jobs;
    plan->dag_plan_ms = lci_now_ms() - t0;
    return true;
}
