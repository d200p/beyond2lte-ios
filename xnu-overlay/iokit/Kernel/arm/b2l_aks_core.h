/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_AKS_CORE_H
#define B2L_AKS_CORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "b2l_code_board.h"
/* As many as IOKit passes: a change of code has 12. What iOS puts into the structure is short; its room for the answers is
 * not (up to 32 KB), and that has no limit here. */
#define B2L_AKS_MAX_SCALARS 16u
#define B2L_AKS_MAX_STRUCTURE 512u
/* b2l_aks_dispatch: a phone without a code. No SEP, no encryption, no
 * persistent keybag: selectors 10 and 11 hand the keychain its keys back in a
 * reversible form that protects nothing (b2l_aks_core.c).
 * b2l_aks_call: the unlock code first (b2l_code_aks.h, docs/passcode.md), then that. */
struct b2l_aks_client { uint8_t opened,closed; };
struct b2l_aks_call {
    uint32_t selector;
    const uint64_t *scalar_input;
    size_t scalar_input_count;
    const void *structure_input;
    size_t structure_input_size;
    size_t scalar_output_capacity,structure_output_capacity;
};
struct b2l_aks_reply {
    uint64_t scalars[B2L_AKS_MAX_SCALARS];
    size_t scalar_count;
    uint8_t structure[B2L_AKS_MAX_STRUCTURE];
    size_t structure_size;
};
enum b2l_aks_result {
    B2L_AKS_SUCCESS=0,B2L_AKS_UNSUPPORTED,B2L_AKS_BAD_ARGUMENT,
    B2L_AKS_NOT_OPEN,B2L_AKS_NOT_FOUND,B2L_AKS_NO_SPACE,
    B2L_AKS_NOT_PERMITTED,B2L_AKS_WAIT,B2L_AKS_NO_MEMORY,B2L_AKS_DISK,B2L_AKS_LOST
};
/* Who calls: how to read its memory, and whether it is one of iOS's own (not an app). */
struct b2l_aks_caller {
    void *ctx;
    bool (*fetch)(void *ctx,uint64_t address,void *to,size_t n);
    bool may;
};
void b2l_aks_client_init(struct b2l_aks_client *);
void b2l_aks_client_close(struct b2l_aks_client *);
enum b2l_aks_result b2l_aks_dispatch(struct b2l_aks_client *,const struct b2l_aks_call *,struct b2l_aks_reply *);
enum b2l_aks_result b2l_aks_call(struct b2l_aks_client *,const struct b2l_aks_caller *,const struct b2l_aks_call *,struct b2l_aks_reply *);
void b2l_aks_code_start(const struct b2l_code_board *,bool forget);
bool b2l_aks_code_locked(void);
bool b2l_aks_code_set(void);
/* the key of the data volume's sealed files, by the class that opens with the first unlock after a start (docs/vault.md) */
enum b2l_aks_result b2l_aks_code_vault(bool wrap,uint8_t key[32],uint8_t item[52]);
enum b2l_aks_result b2l_aks_code_enter(const void *code,size_t n);
void b2l_aks_acm_start(const struct b2l_acm_board *);
int32_t b2l_aks_acm_command(uint64_t who,const void *in,size_t n,void *out,size_t room,size_t *out_n);
void b2l_aks_acm_left(uint64_t who);
#endif
