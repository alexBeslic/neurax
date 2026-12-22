/**
 * @file neurax_model.h
 * @brief Load and inspect Neurax NXB model bundles.
 *
 * Bundles are produced by tools/onnx_to_neurax.py and contain the graph and
 * constants needed by the runtime. The returned graph is owned by its model.
 */
#ifndef NEURAX_MODEL_H
#define NEURAX_MODEL_H

#include "neurax_graph.h"

#include <stddef.h>

/** Opaque owner for a loaded model bundle, graph nodes, tensors, and weights. */
typedef struct neurax_model neurax_model_t;

/**
 * @brief Load and validate an NXB1 bundle from disk.
 * @param path Path to the little-endian model bundle.
 * @param model_out Receives the allocated model on success.
 * @return 0 on success, -1 for malformed data, I/O error, or allocation failure.
 */
int neurax_model_load(const char *path, neurax_model_t **model_out);

/** @brief Free a model and all graph/tensor storage owned by it. */
void neurax_model_release(neurax_model_t *model);

/** @brief Return the model-owned execution graph, or NULL for a null model. */
neurax_graph_t *neurax_model_graph(neurax_model_t *model);

/** @brief Get the number of model input bindings. */
size_t neurax_model_input_count(const neurax_model_t *model);

/** @brief Get the number of model output bindings. */
size_t neurax_model_output_count(const neurax_model_t *model);

/** @brief Get a graph tensor index for one model input binding. */
size_t neurax_model_input_tensor(const neurax_model_t *model, size_t index);

/** @brief Get a graph tensor index for one model output binding. */
size_t neurax_model_output_tensor(const neurax_model_t *model, size_t index);

#endif
