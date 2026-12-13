#pragma once
#include "engine_internal.h"
#include <stdio.h>
extern bool tracing;
void start_case(const char *name);
void finish_case(FILE *matrices, FILE *layers, FILE *pairs);
void start_position(int token);
void start_layer(int l);
void see_matrix(asterism_engine *e, const lin *w, const float *x, const float *y);
void see_gate(const float *g);
void see_state(asterism_engine *e, int li);
void see_router(asterism_engine *e, const int32_t *sel, const float *w, float sum);
void see_expert(int id, const float *x, const float *mid, const float *y, const asterism_act *a, const asterism_act *b);
void see_residual(asterism_engine *e);
void see_prediction(asterism_engine *e, int target, const int32_t *pred);
