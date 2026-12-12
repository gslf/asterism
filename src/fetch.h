// Download of the converted model from Hugging Face.
#ifndef ASTERISM_FETCH_H
#define ASTERISM_FETCH_H

#include <stdbool.h>
#include <stddef.h>

#define FETCH_MODEL_NAME "qwen3.8-flash-next-q4q8.asterism.gguf"

// Puts the published model files that are missing into dir (made when missing): the model and its vision encoder.
// Shows curl's progress on the terminal. false: the model is not there, err says why.
bool asterism_fetch_model(const char *dir, char *err, size_t errlen);

#endif
