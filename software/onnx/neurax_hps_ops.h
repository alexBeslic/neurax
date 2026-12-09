#ifndef NEURAX_HPS_OPS_H
#define NEURAX_HPS_OPS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CPU-side ONNX inference helpers. Tensors use contiguous row-major float32. */
int neurax_hps_lrn_nchw(const float *input, float *output,
                        size_t n, size_t c, size_t h, size_t w,
                        size_t size, float alpha, float beta, float bias);

/* Stable softmax over an axis represented by contiguous outer/axis/inner sizes. */
int neurax_hps_softmax(const float *input, float *output,
                       size_t outer, size_t axis_size, size_t inner);

/* ONNX Gemm: Y = alpha * op(A) * op(B) + beta * C.
 * C may be NULL, scalar (c_count=1), a row bias (c_count=n), or MxN. */
int neurax_hps_gemm(const float *a, const float *b, const float *c,
                    float *y, size_t m, size_t n, size_t k,
                    int trans_a, int trans_b,
                    float alpha, float beta, size_t c_count);

/* Inference Dropout is identity; input/output may alias. */
int neurax_hps_dropout_identity(const float *input, float *output,
                               size_t count);

/* Checked boundary conversion for FPGA tensors (signed Q24.8 words). */
int neurax_hps_quantize_q24_8(const float *input, int32_t *output,
                              size_t count);
/* Select balanced positive input/weight scales whose conservative output bound
 * and both operands fit the signed Q24.8 integer range. */
int neurax_hps_select_q24_8_scales(double max_input, double max_weight,
                                  double max_output_bound,
                                  double *input_scale, double *weight_scale);
/* Applies one positive scale to use the signed Q24.8 range. Since ReLU is
 * positively homogeneous, divide its output by input_scale to restore it. */
int neurax_hps_quantize_q24_8_auto_scale(const float *input, int32_t *output,
                                         size_t count, double *input_scale);
int neurax_hps_dequantize_q24_8(const int32_t *input, float *output,
                                size_t count);

/* Resolve ONNX Reshape shape values (0 copies an input dimension unless
 * allowzero is set; one -1 dimension may be inferred). */
int neurax_hps_reshape_dims(const size_t *input_dims, size_t input_rank,
                            const int64_t *shape_spec, size_t shape_rank,
                            int allowzero, size_t *output_dims,
                            size_t *element_count);

#ifdef __cplusplus
}
#endif

#endif
