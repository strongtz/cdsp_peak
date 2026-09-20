// SPDX-License-Identifier: BSD-3-Clause-Clear
// One RPC launches a gated DSP worker group. All timestamps share the DSP clock.

#define COMPUTE_MAX_WORKERS 16
#define COMPUTE_STACK_BYTES 16384

struct compute_job {
   qurt_sem_t *gate;
   int kernel, iterations, status;
   uint64_t cycles, checksum, timing[4];
};

static void compute_worker(void *opaque)
{
   struct compute_job *job = (struct compute_job *)opaque;
   qurt_sem_down(job->gate);
   job->status = qurt_hvx_lock(QURT_HVX_MODE_128B);
   if (job->status == QURT_EOK) {
      job->status = cdsp_peak_bench_compute(0, job->kernel, job->iterations,
                                           &job->cycles, &job->checksum, job->timing, 4);
      (void)qurt_hvx_unlock();
   } else {
      job->status = AEE_ERESOURCENOTFOUND;
   }
   qurt_thread_exit(QURT_EOK);
}

int cdsp_peak_bench_compute_parallel(remote_handle64 handle, int kernel, int iterations,
                                     int workers, uint64_t *cycles, uint64_t *checksum,
                                     uint64_t *dsp_us)
{
   (void)handle;
   if (!cycles || !checksum || !dsp_us || iterations < 1 || workers < 1 ||
       workers > COMPUTE_MAX_WORKERS) return AEE_EBADPARM;
   unsigned int available = (qurt_hvx_get_units() >> 8) & 0xffu;
   if ((unsigned int)workers > available) return AEE_EBADPARM;
   struct compute_job jobs[COMPUTE_MAX_WORKERS] = {0};
   qurt_thread_t threads[COMPUTE_MAX_WORKERS];
   // Each invocation owns its stacks; concurrent RPC clients cannot race on them.
   void *allocation = malloc((size_t)workers * COMPUTE_STACK_BYTES + 127u);
   if (!allocation) return AEE_ENOMEMORY;
   uint8_t *stacks = (uint8_t *)(((uintptr_t)allocation + 127u) & ~(uintptr_t)127u);
   qurt_sem_t gate;
   qurt_sem_init_val(&gate, 0);
   int created = 0, status = AEE_SUCCESS;
   for (int i = 0; i < workers; ++i) {
      jobs[i].gate = &gate;
      jobs[i].kernel = kernel;
      jobs[i].iterations = iterations;
      qurt_thread_attr_t attr;
      qurt_thread_attr_init(&attr);
      qurt_thread_attr_set_stack_addr(&attr, stacks + (size_t)i * COMPUTE_STACK_BYTES);
      qurt_thread_attr_set_stack_size(&attr, COMPUTE_STACK_BYTES);
      qurt_thread_attr_set_priority(&attr, QURT_THREAD_ATTR_PRIORITY_DEFAULT / 2);
      qurt_thread_attr_set_name(&attr, "cdsp-compute");
      if (qurt_thread_create(&threads[i], &attr, compute_worker, &jobs[i]) != QURT_EOK) {
         status = AEE_EQURTTHREADCREATE;
         break;
      }
      ++created;
   }
   // Release even a partially created group so failure cleanup cannot deadlock.
   for (int i = 0; i < created; ++i) qurt_sem_up(&gate);
   for (int i = 0; i < created; ++i) {
      int exit_status;
      (void)qurt_thread_join(threads[i], &exit_status);
      if (jobs[i].status) status = jobs[i].status;
   }
   qurt_sem_destroy(&gate);
   free(allocation);
   if (status) return status;
   uint64_t first_cycle = UINT64_MAX, last_cycle = 0;
   uint64_t first_us = UINT64_MAX, last_us = 0;
   *checksum = 0xcbf29ce484222325ULL;
   for (int i = 0; i < workers; ++i) {
      if (jobs[i].timing[0] < first_cycle) first_cycle = jobs[i].timing[0];
      if (jobs[i].timing[1] > last_cycle) last_cycle = jobs[i].timing[1];
      if (jobs[i].timing[2] < first_us) first_us = jobs[i].timing[2];
      if (jobs[i].timing[3] > last_us) last_us = jobs[i].timing[3];
      *checksum ^= jobs[i].checksum + (uint64_t)i * 0x9e3779b97f4a7c15ULL;
      *checksum *= 0x100000001b3ULL;
   }
   *cycles = last_cycle - first_cycle;
   *dsp_us = last_us - first_us;
   return AEE_SUCCESS;
}
