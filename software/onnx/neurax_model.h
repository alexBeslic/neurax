#ifndef NEURAX_MODEL_H
#define NEURAX_MODEL_H

#include "neurax_graph.h"

#include <stddef.h>

typedef struct neurax_model neurax_model_t;

/* Load a little-endian NXB1 model bundle produced by tools/onnx_to_neurax.py. */
int neurax_model_load(const char *path, neurax_model_t **model_out);
void neurax_model_release(neurax_model_t *model);

neurax_graph_t *neurax_model_graph(neurax_model_t *model);
size_t neurax_model_input_count(const neurax_model_t *model);
size_t neurax_model_output_count(const neurax_model_t *model);
size_t neurax_model_input_tensor(const neurax_model_t *model, size_t index);
size_t neurax_model_output_tensor(const neurax_model_t *model, size_t index);

#endif
