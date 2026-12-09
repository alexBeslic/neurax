#include "neurax_hps_ops.h"

#include <math.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

static int checked_mul_size(size_t a, size_t b, size_t *result)
{
    if (!result || (a != 0 && b > SIZE_MAX / a))
        return -1;
    *result = a * b;
    return 0;
}

static int tensor_elements(const size_t *dims, size_t rank, size_t *count)
{
    size_t product = 1;
    if (!dims || !count || rank == 0)
        return -1;
    for (size_t i = 0; i < rank; ++i) {
        if (dims[i] == 0 || checked_mul_size(product, dims[i], &product) < 0)
            return -1;
    }
    *count = product;
    return 0;
}

int neurax_hps_lrn_nchw(const float *input, float *output,
                        size_t n, size_t c, size_t h, size_t w,
                        size_t size, float alpha, float beta, float bias)
{
    size_t spatial, plane, total;
    if (!input || !output || n == 0 || c == 0 || h == 0 || w == 0 ||
        size == 0 || !isfinite(alpha) || !isfinite(beta) || !isfinite(bias) ||
        checked_mul_size(h, w, &spatial) < 0 ||
        checked_mul_size(c, spatial, &plane) < 0 ||
        checked_mul_size(n, plane, &total) < 0)
        return -1;

    const size_t before = size / 2;
    const double scale = (double)alpha / (double)size;
    for (size_t batch = 0; batch < n; ++batch) {
        const size_t batch_base = batch * plane;
        for (size_t channel = 0; channel < c; ++channel) {
            size_t first = channel > before ? channel - before : 0;
            size_t last = first + size;
            if (last > c)
                last = c;
            if (last - first > size)
                first = last - size;
            for (size_t pos = 0; pos < spatial; ++pos) {
                double sum_sq = 0.0;
                for (size_t neighbor = first; neighbor < last; ++neighbor) {
                    const double value = input[batch_base + neighbor * spatial + pos];
                    sum_sq += value * value;
                }
                const size_t index = batch_base + channel * spatial + pos;
                const double denominator = pow((double)bias + scale * sum_sq,
                                               (double)beta);
                if (!isfinite(denominator) || denominator == 0.0)
                    return -1;
                output[index] = (float)((double)input[index] / denominator);
            }
        }
    }
    (void)total;
    return 0;
}

int neurax_hps_softmax(const float *input, float *output,
                       size_t outer, size_t axis_size, size_t inner)
{
    size_t rows, total;
    if (!input || !output || outer == 0 || axis_size == 0 || inner == 0 ||
        checked_mul_size(outer, inner, &rows) < 0 ||
        checked_mul_size(rows, axis_size, &total) < 0)
        return -1;

    for (size_t o = 0; o < outer; ++o) {
        for (size_t i = 0; i < inner; ++i) {
            const size_t base = o * axis_size * inner + i;
            float max_value = input[base];
            for (size_t a = 1; a < axis_size; ++a) {
                const float value = input[base + a * inner];
                if (!isfinite(value))
                    return -1;
                if (value > max_value)
                    max_value = value;
            }
            double sum = 0.0;
            for (size_t a = 0; a < axis_size; ++a) {
                const double value = exp((double)input[base + a * inner] - max_value);
                output[base + a * inner] = (float)value;
                sum += value;
            }
            if (!isfinite(sum) || sum == 0.0)
                return -1;
            for (size_t a = 0; a < axis_size; ++a)
                output[base + a * inner] = (float)(output[base + a * inner] / sum);
        }
    }
    (void)total;
    return 0;
}

int neurax_hps_gemm(const float *a, const float *b, const float *c,
                    float *y, size_t m, size_t n, size_t k,
                    int trans_a, int trans_b,
                    float alpha, float beta, size_t c_count)
{
    size_t a_count, b_count, y_count;
    if (!a || !b || !y || m == 0 || n == 0 || k == 0 ||
        checked_mul_size(m, k, &a_count) < 0 ||
        checked_mul_size(k, n, &b_count) < 0 ||
        checked_mul_size(m, n, &y_count) < 0 ||
        (c && c_count != 1 && c_count != n && c_count != y_count) ||
        (!c && c_count != 0) || !isfinite(alpha) || !isfinite(beta))
        return -1;
    (void)a_count;
    (void)b_count;

    for (size_t row = 0; row < m; ++row) {
        for (size_t col = 0; col < n; ++col) {
            double sum = 0.0;
            for (size_t inner = 0; inner < k; ++inner) {
                const size_t a_index = trans_a ? inner * m + row : row * k + inner;
                const size_t b_index = trans_b ? col * k + inner : inner * n + col;
                sum += (double)a[a_index] * (double)b[b_index];
            }
            const size_t out_index = row * n + col;
            double value = (double)alpha * sum;
            if (c)
                value += (double)beta * c[c_count == 1 ? 0 :
                                          (c_count == n ? col : out_index)];
            y[out_index] = (float)value;
        }
    }
    return 0;
}

int neurax_hps_dropout_identity(const float *input, float *output,
                               size_t count)
{
    size_t bytes;
    if ((!input || !output) && count != 0)
        return -1;
    if (checked_mul_size(count, sizeof(float), &bytes) < 0)
        return -1;
    if (input != output && bytes != 0)
        memmove(output, input, bytes);
    return 0;
}

int neurax_hps_quantize_q24_8(const float *input, int32_t *output,
                              size_t count)
{
    if ((!input || !output) && count != 0)
        return -1;

    for (size_t i = 0; i < count; ++i) {
        const double scaled = (double)input[i] * 256.0;
        if (!isfinite(scaled) || scaled <= (double)INT32_MIN - 0.5 ||
            scaled >= (double)INT32_MAX + 0.5)
            return -1;
    }
    for (size_t i = 0; i < count; ++i)
        output[i] = (int32_t)llround((double)input[i] * 256.0);
    return 0;
}

int neurax_hps_select_q24_8_scales(double max_input, double max_weight,
                                  double max_output_bound,
                                  double *input_scale, double *weight_scale)
{
    if (!input_scale || !weight_scale || !isfinite(max_input) ||
        !isfinite(max_weight) || !isfinite(max_output_bound) ||
        max_input < 0.0 || max_weight < 0.0 || max_output_bound < 0.0)
        return -1;

    if (max_output_bound == 0.0) {
        *input_scale = 1.0;
        *weight_scale = 1.0;
        return 0;
    }

    const double safe_limit = ((double)INT32_MAX / 256.0) * 0.95;
    const double input_limit = max_input > 0.0
                             ? safe_limit / max_input : HUGE_VAL;
    const double weight_limit = max_weight > 0.0
                              ? safe_limit / max_weight : HUGE_VAL;
    const double output_limit = safe_limit / max_output_bound;
    const double operand_product_limit = input_limit * weight_limit;
    const double product_limit = fmin(output_limit, operand_product_limit);
    if (!(product_limit > 0.0) || !isfinite(product_limit))
        return -1;

    double input_factor = sqrt(product_limit);
    double weight_factor = product_limit / input_factor;
    if (input_factor > input_limit) {
        input_factor = input_limit;
        weight_factor = product_limit / input_factor;
    }
    if (weight_factor > weight_limit) {
        weight_factor = weight_limit;
        input_factor = product_limit / weight_factor;
    }
    if (!(input_factor > 0.0) || !(weight_factor > 0.0) ||
        !isfinite(input_factor) || !isfinite(weight_factor) ||
        input_factor > input_limit || weight_factor > weight_limit ||
        input_factor * weight_factor > output_limit * (1.0 + 1e-12))
        return -1;

    *input_scale = input_factor;
    *weight_scale = weight_factor;
    return 0;
}

int neurax_hps_quantize_q24_8_auto_scale(const float *input, int32_t *output,
                                         size_t count, double *input_scale)
{
    if ((!input || !output) && count != 0)
        return -1;
    if (!input_scale || count == 0)
        return -1;

    double max_abs = 0.0;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(input[i]))
            return -1;
        const double magnitude = fabs((double)input[i]);
        if (magnitude > max_abs)
            max_abs = magnitude;
    }

    /* Leave headroom for llround and signed Q24.8's asymmetric endpoints. */
    const double safe_limit = ((double)INT32_MAX / 256.0) * 0.95;
    /* ReLU is homogeneous for positive scales; use the full integer range to
     * minimize quantization error, scaling either up or down as needed. */
    const double scale = max_abs > 0.0 ? safe_limit / max_abs : 1.0;
    for (size_t i = 0; i < count; ++i) {
        const double quantized = (double)input[i] * scale * 256.0;
        if (!isfinite(quantized) || quantized < (double)INT32_MIN + 1.0 ||
            quantized > (double)INT32_MAX - 1.0)
            return -1;
        output[i] = (int32_t)llround(quantized);
    }
    *input_scale = scale;
    return 0;
}

int neurax_hps_dequantize_q24_8(const int32_t *input, float *output,
                                size_t count)
{
    if ((!input || !output) && count != 0)
        return -1;
    for (size_t i = 0; i < count; ++i)
        output[i] = (float)input[i] / 256.0f;
    return 0;
}

int neurax_hps_reshape_dims(const size_t *input_dims, size_t input_rank,
                            const int64_t *shape_spec, size_t shape_rank,
                            int allowzero, size_t *output_dims,
                            size_t *element_count)
{
    size_t input_count, known_product = 1;
    size_t infer_index = SIZE_MAX;
    if (!input_dims || !shape_spec || !output_dims || !element_count ||
        input_rank == 0 || shape_rank == 0 ||
        tensor_elements(input_dims, input_rank, &input_count) < 0)
        return -1;

    for (size_t i = 0; i < shape_rank; ++i) {
        const int64_t dim = shape_spec[i];
        if (dim == -1) {
            if (infer_index != SIZE_MAX)
                return -1;
            infer_index = i;
            output_dims[i] = 1;
        } else if (dim == 0 && !allowzero) {
            if (i >= input_rank)
                return -1;
            output_dims[i] = input_dims[i];
        } else if (dim < 0) {
            return -1;
        } else {
            output_dims[i] = (size_t)dim;
        }
        if (output_dims[i] == 0) {
            if (allowzero && infer_index != SIZE_MAX)
                return -1;
            known_product = 0;
        } else if (checked_mul_size(known_product, output_dims[i],
                                   &known_product) < 0) {
            return -1;
        }
    }

    if (infer_index != SIZE_MAX) {
        if (known_product == 0 || input_count % known_product != 0)
            return -1;
        output_dims[infer_index] = input_count / known_product;
    } else if (known_product != input_count) {
        return -1;
    }
    *element_count = input_count;
    return 0;
}
