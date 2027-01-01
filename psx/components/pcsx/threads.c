#include "pcsxr-threads.h"
#include "rg_perf.h"
#include "esp_pthread.h"
#include <pthread.h>
#include <stdlib.h>

int pcsxr_sthread_core_count = 2;

struct sthread { pthread_t handle; void (*run)(void *); };
struct slock { pthread_mutex_t mutex; };
struct scond { pthread_cond_t condition; };

void pcsxr_sthread_init(void) {}

static void *run_gpu(void *arg)
{
    sthread_t *thread = arg;
    thread->run(NULL);
    return NULL;
}

sthread_t *pcsxr_sthread_create(void (*run)(void *), enum pcsxr_thread_type type)
{
    if (type != PCSXRT_GPU)
        return NULL;

    sthread_t *thread = malloc(sizeof(*thread));
    if (!thread)
        return NULL;
    thread->run = run;
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.thread_name = "psx_gpu";
    cfg.stack_size = 12288;
    cfg.pin_to_core = 1;
    if (esp_pthread_set_cfg(&cfg) != ESP_OK ||
        pthread_create(&thread->handle, NULL, run_gpu, thread) != 0)
    {
        free(thread);
        return NULL;
    }
    return thread;
}

void sthread_join(sthread_t *thread)
{
    pthread_join(thread->handle, NULL);
    free(thread);
}

slock_t *slock_new(void)
{
    slock_t *lock = malloc(sizeof(*lock));
    if (lock && pthread_mutex_init(&lock->mutex, NULL) != 0)
    {
        free(lock);
        return NULL;
    }
    return lock;
}

void slock_free(slock_t *lock)
{
    pthread_mutex_destroy(&lock->mutex);
    free(lock);
}

void slock_lock(slock_t *lock) { pthread_mutex_lock(&lock->mutex); }
void slock_unlock(slock_t *lock) { pthread_mutex_unlock(&lock->mutex); }

scond_t *scond_new(void)
{
    scond_t *cond = malloc(sizeof(*cond));
    if (cond && pthread_cond_init(&cond->condition, NULL) != 0)
    {
        free(cond);
        return NULL;
    }
    return cond;
}

void scond_free(scond_t *cond)
{
    pthread_cond_destroy(&cond->condition);
    free(cond);
}

void scond_wait(scond_t *cond, slock_t *lock)
{
#ifdef RG_PERF_PROFILE
    // Only count the emulation task's stalls, excluding GPU worker sleep.
    RG_PERF_BEGIN(wait);
#endif
    pthread_cond_wait(&cond->condition, &lock->mutex);
#ifdef RG_PERF_PROFILE
    if (wait.core == 0)
        RG_PERF_END(WAIT, wait);
#endif
}

void scond_signal(scond_t *cond) { pthread_cond_signal(&cond->condition); }
