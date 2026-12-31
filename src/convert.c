// Coordinate metadata, tokenizer and language model conversion.
#define _GNU_SOURCE
#include "convert/internal.h"

int convert_run(const convert_opts *o) {
    cvt_init_scales();
    if (o->imatrix) cvt_imx_load(o->imatrix);
    char err[512];
    st_model *m = st_open(o->src_dir, err, sizeof(err));
    if (!m) { fprintf(stderr, "asterism convert: %s\n", err); return 1; }
    const st_tensor *head = cvt_need(m, "lm_head.weight");
    const st_tensor *embed = cvt_need(m, SRC "embed_tokens.weight");
    if (head->ndim != 2 || head->shape[0] != Q_VOCAB || head->shape[1] != Q_H ||
        embed->ndim != 2 || embed->shape[0] != Q_VOCAB || embed->shape[1] != Q_H)
        asterism_die("convert: checkpoint does not match " Q_NAME);
    char tpath[4096];
    snprintf(tpath, sizeof(tpath), "%s/tokenizer.json", o->src_dir);
    tokenizer *tok = tok_load_hf_json(tpath, err, sizeof(err));
    if (!tok) { fprintf(stderr, "asterism convert: tokenizer: %s\n", err); return 1; }
    snprintf(tpath, sizeof(tpath), "%s/chat_template.jinja", o->src_dir);
    char *tmpl = asterism_read_file(tpath, NULL);

    cvt c = {.m = m, .o = o, .t0 = asterism_now()};
    c.w = gguf_writer_new(o->out_path, 4096);
    if (!c.w) { fprintf(stderr, "asterism convert: cannot create %s\n", o->out_path); return 1; }
    const int NL = o->max_layers > 0 && o->max_layers < Q_N_LAYER ? o->max_layers : Q_N_LAYER;
    const bool with_ngram = NL > Q_PLE_LAYER && !o->no_ngram;

    // ---------------- metadata ----------------
    gguf_w_str(c.w, "general.architecture", Q_ARCH);
    gguf_w_str(c.w, "general.name", Q_NAME " (⁂ asterism)");
    gguf_w_str(c.w, "asterism.version", ASTERISM_VERSION);
    gguf_w_u32(c.w, "asterism.n_layer", (uint32_t)NL);
    gguf_w_u32(c.w, "asterism.n_layer_full", Q_N_LAYER);
    gguf_w_u32(c.w, "asterism.n_embd", Q_H);
    gguf_w_u32(c.w, "asterism.n_expert", Q_N_EXPERT);
    gguf_w_u32(c.w, "asterism.expert_type", (uint32_t)o->t_experts);
    gguf_w_u64(c.w, "asterism.expert_blob_bytes", convert_expert_blob_bytes(o->t_experts));
    char recipe[256];
    snprintf(recipe, sizeof(recipe), "dense=%s hc=%s shared=%s router=%s ple=%s experts=%s head=%s screen=%s embed=%s rot8=%d%s",
             asterism_qtype_name(o->t_dense), asterism_qtype_name(o->t_hc), asterism_qtype_name(o->t_shared), asterism_qtype_name(o->t_router),
             asterism_qtype_name(o->t_ple), asterism_qtype_name(o->t_experts), asterism_qtype_name(o->t_head),
             o->t_head_screen > 0 ? asterism_qtype_name(o->t_head_screen) : "none", asterism_qtype_name(o->t_embed), o->rot8,
             o->imatrix ? " imatrix" : "");
    gguf_w_str(c.w, "asterism.recipe", recipe);
    if (tmpl) gguf_w_str(c.w, "tokenizer.chat_template", tmpl);
    gguf_w_u32(c.w, "tokenizer.split", (uint32_t)tok_get_split(tok));
    tok_export te;
    tok_get_export(tok, &te);
    gguf_w_u32(c.w, "tokenizer.n_vocab", (uint32_t)te.n_vocab);
    {
        uint64_t total = 0;
        for (int i = 0; i < te.n_vocab; i++) total += te.piece_len[i];
        uint8_t *blob = asterism_malloc(total + 1);
        int32_t *lens = asterism_malloc(sizeof(int32_t) * te.n_vocab);
        uint64_t off = 0;
        for (int i = 0; i < te.n_vocab; i++) {
            lens[i] = te.pieces[i] ? (int32_t)te.piece_len[i] : -1;
            if (te.pieces[i]) { memcpy(blob + off, te.pieces[i], te.piece_len[i]); off += te.piece_len[i]; }
        }
        gguf_w_arr_u8(c.w, "tokenizer.piece_bytes", blob, off);
        gguf_w_arr_i32(c.w, "tokenizer.piece_len", lens, (uint64_t)te.n_vocab);
        free(blob);
        free(lens);
        gguf_w_arr_i32(c.w, "tokenizer.merge_a", te.merge_a, (uint64_t)te.n_merges);
        gguf_w_arr_i32(c.w, "tokenizer.merge_b", te.merge_b, (uint64_t)te.n_merges);
        gguf_w_arr_i32(c.w, "tokenizer.merge_res", te.merge_res, (uint64_t)te.n_merges);
        gguf_w_arr_i32(c.w, "tokenizer.added_ids", te.added_ids, (uint64_t)te.n_added);
        gguf_w_arr_str(c.w, "tokenizer.added_str", te.added_str, (uint64_t)te.n_added);
        gguf_w_arr_u8(c.w, "tokenizer.added_special", te.added_special, (uint64_t)te.n_added);
    }

    // ---------------- declarations ----------------
    // MTP: one more decoder layer (QSA + MoE) for speculative decoding, stored as "mtp.blk" (+ experts "mtp.experts")
    const bool with_mtp = NL == Q_N_LAYER && st_find(m, "mtp.fc_embedding.weight");
    char name[256];
#define DN(fmt, ...) (snprintf(name, sizeof(name), fmt, __VA_ARGS__), name)
    cvt_declare_mat(&c, "token_embd.weight", o->t_embed, Q_VOCAB, Q_H);
    cvt_declare_mat(&c, "output.weight", o->t_head, Q_VOCAB, Q_H);
    if (o->t_head_screen > 0) cvt_declare_mat(&c, "output_screen.weight", o->t_head_screen, Q_VOCAB, Q_H);
    cvt_declare_hc(&c, "mixer", false);
    for (int l = 0; l < NL; l++) {
        char blk[32];
        snprintf(blk, sizeof(blk), "blk.%d", l);
        cvt_declare_block(&c, blk, q_is_attn(l), l == Q_PLE_LAYER && with_ngram);
    }
    if (with_mtp) {
        cvt_declare_mat(&c, "mtp.fc_emb", o->t_dense, Q_H, Q_H);
        cvt_declare_mat(&c, "mtp.fc_hid", o->t_dense, Q_H, Q_H);
        cvt_declare_f32(&c, "mtp.norm_emb", Q_H);
        cvt_declare_f32(&c, "mtp.norm_hid", Q_HCW);
        cvt_declare_hc(&c, "mtp.mixer", false);
        cvt_declare_block(&c, "mtp.blk", true, false);
        gguf_w_u32(c.w, "asterism.mtp_layers", Q_MTP_LAYERS);
    }
    // n-gram table: contiguous shards of raw FP8 rows
    int ng_shards = 0;
    if (with_ngram) {
        uint64_t ng_rows = 0;
        for (;; ng_shards++) {
            const st_tensor *t = st_find(m, DN(SRC "layers.%d.ple.ple_embedding.ngram_embedding.shard_%d.weight", Q_PLE_LAYER, ng_shards));
            if (!t) break;
            if (t->dtype != ST_F8_E4M3 || t->shape[1] != Q_NG_DIM) asterism_die("convert: unexpected n-gram shard %s", t->name);
            ng_rows += (uint64_t)t->shape[0];
        }
        gguf_w_u32(c.w, "asterism.ngram_shards", (uint32_t)ng_shards);
        uint64_t ne[2] = {Q_NG_DIM, ng_rows};
        gguf_w_tensor(c.w, "ngram.table", ASTERISM_T_FP8, 2, ne, ng_rows * Q_NG_DIM);
        cvt_declare_f32(&c, "ngram.scale", 1);  // FP8Embedding: every row is multiplied by this per-tensor scale
    }
    // experts last: they arrive last from the download and dominate the file
    const uint64_t blob = convert_expert_blob_bytes(o->t_experts);
    for (int l = 0; l <= NL; l++) {
        if (l == NL && !with_mtp) break;
        uint64_t ne[2] = {blob, Q_N_EXPERT};
        gguf_w_tensor(c.w, l < NL ? DN("blk.%d.experts", l) : "mtp.experts", ASTERISM_T_EXPERTS, 2, ne, blob * Q_N_EXPERT);
    }
    if (!gguf_w_header(c.w)) asterism_die("convert: header write failed");
    cvt_progress(&c, "header written");

    // ---------------- data ----------------
    {
        // embeddings and head are row-addressed at runtime: never rotated
        int64_t r, cc;
        float *E = cvt_load(m, SRC "embed_tokens.weight", &r, &cc);
        void *buf = asterism_aligned(64, cvt_mat_bytes(o->t_embed, Q_VOCAB, Q_H));
        cvt_encode(E, Q_VOCAB, Q_H, o->t_embed, false, o->threads, NULL, buf);
        cvt_put(&c, buf, cvt_mat_bytes(o->t_embed, Q_VOCAB, Q_H));
        asterism_aligned_free(buf);
        free(E);
        float *Hd = cvt_load(m, "lm_head.weight", &r, &cc);
        buf = asterism_aligned(64, cvt_mat_bytes(o->t_head, Q_VOCAB, Q_H));
        cvt_encode(Hd, Q_VOCAB, Q_H, o->t_head, false, o->threads, cvt_imx_get("output.weight", Q_H), buf);
        cvt_put(&c, buf, cvt_mat_bytes(o->t_head, Q_VOCAB, Q_H));
        asterism_aligned_free(buf);
        if (o->t_head_screen > 0) {
            buf = asterism_aligned(64, cvt_mat_bytes(o->t_head_screen, Q_VOCAB, Q_H));
            cvt_encode(Hd, Q_VOCAB, Q_H, o->t_head_screen, false, o->threads, cvt_imx_get("output.weight", Q_H), buf);
            cvt_put(&c, buf, cvt_mat_bytes(o->t_head_screen, Q_VOCAB, Q_H));
            asterism_aligned_free(buf);
        }
        free(Hd);
        cvt_progress(&c, "embeddings and head");
    }
    cvt_write_hc(&c, SRC "hyper_connection_mixer.", "mixer", false);
    for (int l = 0; l < NL; l++) {
        char src[128], dst[32];
        snprintf(src, sizeof(src), SRC "layers.%d.", l);
        snprintf(dst, sizeof(dst), "blk.%d", l);
        cvt_write_block(&c, src, dst, q_is_attn(l), l == Q_PLE_LAYER && with_ngram);
        char msg[64];
        snprintf(msg, sizeof(msg), "layer %d dense part", l);
        cvt_progress(&c, msg);
    }
    if (with_mtp) {
        cvt_write_mat(&c, "mtp.fc_embedding.weight", "mtp.fc_emb", o->t_dense, Q_H, Q_H, o->rot8);
        cvt_write_mat(&c, "mtp.fc_hidden.weight", "mtp.fc_hid", o->t_dense, Q_H, Q_H, o->rot8);
        cvt_write_vec(&c, "mtp.pre_fc_norm_embedding.weight", Q_H, true);
        cvt_write_vec(&c, "mtp.pre_fc_norm_hidden.weight", Q_HCW, true);
        cvt_write_hc(&c, "mtp.hyper_connection_mixer.", "mtp.mixer", false);
        cvt_write_block(&c, "mtp.layers.0.", "mtp.blk", true, false);
        cvt_progress(&c, "MTP dense part");
    }
    if (with_ngram) {
        // the runtime recomputes the hashing parameters: check them against the checkpoint's buffers
        int64_t mult[3], prime[Q_NG_HEADS], offset[Q_NG_HEADS];
        q_ngram_params(mult, prime, offset);
        static const char *buf_name[3] = {"layer_multipliers", "ngram_heads_vocab_sizes", "ngram_heads_offsets"};
        const int64_t *want[3] = {mult, prime, offset};
        const int want_n[3] = {3, Q_NG_HEADS, Q_NG_HEADS};
        for (int b = 0; b < 3; b++) {
            const st_tensor *t = cvt_need(m, SRC "layers.%d.ple.ple_embedding.%s", Q_PLE_LAYER, buf_name[b]);
            if (t->dtype != ST_I64 || st_numel(t) != want_n[b]) asterism_die("convert: unexpected %s", t->name);
            int64_t *v = (int64_t *)cvt_read_all(m, t);
            for (int i = 0; i < want_n[b]; i++)
                if (v[i] != want[b][i]) asterism_die("convert: n-gram %s[%d] = %lld, expected %lld", buf_name[b], i, (long long)v[i], (long long)want[b][i]);
            free(v);
        }
        for (int s = 0; s < ng_shards; s++) {
            const st_tensor *t = cvt_need(m, SRC "layers.%d.ple.ple_embedding.ngram_embedding.shard_%d.weight", Q_PLE_LAYER, s);
            uint8_t *b = cvt_read_all(m, t);
            if (!gguf_w_data(c.w, b, t->nbytes)) asterism_die("convert: write failed");
            free(b);
            if (s % 16 == 15) {
                char msg[64];
                snprintf(msg, sizeof(msg), "n-gram table %d/%d shards", s + 1, ng_shards);
                cvt_progress(&c, msg);
            }
        }
        if (!gguf_w_tensor_done(c.w)) asterism_die("convert: write failed");
        cvt_write_vec(&c, SRC "layers.1.ple.ple_embedding.ngram_embedding.weight_scale", 1, false);
    }

    // ---------------- experts ----------------
    const int et = o->t_experts;
    const uint64_t b_gu = cvt_mat_bytes(et, 2 * Q_FF, Q_H);
    uint8_t *layer_buf = asterism_aligned(4096, blob * Q_N_EXPERT);
    for (int l = 0; l <= NL; l++) {
        if (l == NL && !with_mtp) break;
        char base[128], dbase[32];
        if (l < NL) snprintf(base, sizeof(base), SRC "layers.%d.mlp.experts.", l);
        else snprintf(base, sizeof(base), "mtp.layers.0.mlp.experts.");
        if (l < NL) snprintf(dbase, sizeof(dbase), "blk.%d.experts.", l);
        else snprintf(dbase, sizeof(dbase), "mtp.experts.");
        // wait for the whole layer first (the reads below run in parallel)
        static const char *nm[3] = {"gate_proj", "up_proj", "down_proj"};
        for (int e = 0; e < Q_N_EXPERT; e++)
            for (int w = 0; w < 3; w++) {
                cvt_need(m, "%s%d.%s.weight", base, e, nm[w]);
                cvt_need(m, "%s%d.%s.weight_scale_inv", base, e, nm[w]);
            }
        memset(layer_buf, 0, blob * Q_N_EXPERT);
        int nthreads = o->threads > 0 ? o->threads : omp_get_max_threads();
        #pragma omp parallel for num_threads(nthreads) schedule(dynamic, 1)
        for (int e = 0; e < Q_N_EXPERT; e++) {
            char nb[512];
            int64_t r, cc;
            snprintf(nb, sizeof(nb), "%s%d.gate_proj.weight", base, e);
            float *G = cvt_load(m, nb, &r, &cc);
            snprintf(nb, sizeof(nb), "%s%d.up_proj.weight", base, e);
            float *U = cvt_load(m, nb, &r, &cc);
            snprintf(nb, sizeof(nb), "%s%d.down_proj.weight", base, e);
            float *D = cvt_load(m, nb, &r, &cc);
            float *GU = asterism_malloc(sizeof(float) * 2 * Q_FF * Q_H);
            memcpy(GU, G, sizeof(float) * Q_FF * Q_H);
            memcpy(GU + (size_t)Q_FF * Q_H, U, sizeof(float) * Q_FF * Q_H);
            uint8_t *dst = layer_buf + (size_t)e * blob;
            char in1[64], in2[64];
            snprintf(in1, sizeof(in1), "%s%d.gate_up", dbase, e);
            snprintf(in2, sizeof(in2), "%s%d.down", dbase, e);
            cvt_encode(GU, 2 * Q_FF, Q_H, et, o->rot8, 1, cvt_imx_get(in1, Q_H), dst);
            cvt_encode(D, Q_H, Q_FF, et, o->rot8, 1, cvt_imx_get(in2, Q_FF), dst + b_gu);
            free(G); free(U); free(D); free(GU);
        }
        cvt_put(&c, layer_buf, blob * Q_N_EXPERT);
        char msg[64];
        if (l < NL) snprintf(msg, sizeof(msg), "layer %d experts (%.2f MiB/expert)", l, blob / 1048576.0);
        else snprintf(msg, sizeof(msg), "MTP experts");
        cvt_progress(&c, msg);
    }
    asterism_aligned_free(layer_buf);
    if (!gguf_writer_close(c.w)) asterism_die("convert: finalize failed");
    cvt_progress(&c, "done");
    tok_free(tok);
    free(tmpl);
    st_close(m);
    return 0;
}
