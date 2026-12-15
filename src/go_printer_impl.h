#ifndef MEP_GO_PRINTER_IMPL_H
#define MEP_GO_PRINTER_IMPL_H

#include "go_print_expr.h"

#ifdef __cplusplus
extern "C" {
#endif

void go_print_ast_token(GoPrinter *p, GoToken token);
void go_print_ast_space(GoPrinter *p, unsigned char space);
void go_print_ast_mode(GoPrinter *p, int flags);
void go_print_ast_text(GoPrinter *p, StrView text);
void go_print_ast_set_pos(GoPrinter *p, GoAstPos pos);
int go_print_ast_line(const GoPrinter *p, GoAstPos pos);
int go_print_ast_linebreak(GoPrinter *p, int line, int min, unsigned char space, bool section);
void go_print_ast_expr(GoPrinter *p, GoAstNode *node);
bool go_print_ast_measure(GoPrinter *p, GoAstNode *node, int max_size, int *size);
void go_print_ast_stmt(GoPrinter *p, GoAstNode *stmt, bool next_is_rbrace);
int go_print_ast_header_width(GoPrinter *p, GoAstPos start, int column);
void go_print_ast_body(GoPrinter *p, int header_size, unsigned char separator, GoAstBlockStmt *body);
void go_print_ast_decl(GoPrinter *p, GoAstNode *node);
void go_print_ast_spec(GoPrinter *p, GoAstNode *node, size_t declaration_count, bool indent);
void go_print_ast_file(GoPrinter *p, GoAstFile *file);

#ifdef __cplusplus
}
#endif
#endif
