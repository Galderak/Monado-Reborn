// The inference helper only uses row-major, non-transposed SGEMM.
// Each worker process already owns a CPU lane.
#include <algorithm>
#include <cstdlib>
extern "C" void openblas_set_num_threads(int) {}
extern "C" void cblas_sgemm(int order, int ta, int tb, int m, int n, int k,
    float alpha, const float *a, int lda, const float *b, int ldb,
    float beta, float *out, int stride) {
    if (order != 101 || ta != 111 || tb != 111 || alpha != 1 || beta != 0)
        std::abort();
    for (int i = 0; i < m; ++i) {
        float *row = out + i * stride;
        std::fill(row, row + n, 0.f);
        for (int l = 0; l < k; ++l)
            for (int j = 0; j < n; ++j)
                row[j] += a[i * lda + l] * b[l * ldb + j];
    }
}
