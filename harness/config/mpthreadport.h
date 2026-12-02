typedef struct _mp_thread_mutex_t {
    int locked;
} mp_thread_mutex_t;

typedef struct _mp_thread_recursive_mutex_t {
    int depth;
} mp_thread_recursive_mutex_t;
