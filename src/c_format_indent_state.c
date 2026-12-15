#include "c_format_indent_state.h"

void cfmt_indent_stack_copy(CFmtIndentStack *destination, const CFmtIndentStack *source) {
    if (destination == source) return;
    if (source->len) {
        array_reserve(destination, source->len);
        memcpy(destination->items, source->items, source->len * sizeof *source->items);
    }
    destination->len = source->len;
}

void cfmt_indent_stack_free(CFmtIndentStack *stack) {
    array_free(stack);
}

void cfmt_indent_stack_push(CFmtIndentStack *stack, CFmtIndentFrame frame) {
    array_push(stack, frame);
}

void cfmt_indent_stack_close_expressions(CFmtIndentStack *stack, unsigned count) {
    if (!count || stack->len <= 1) return;
    unsigned variable = array_last(stack).VariablePos;
    size_t removable = stack->len - 1;
    stack->len -= count < removable ? count : removable;
    array_last(stack).VariablePos = variable;
}

void cfmt_indent_stack_break_parameters(CFmtIndentStack *stack) {
    for (size_t i = 0; i < stack->len; ++i) stack->items[i].BreakBeforeParameter = true;
}

void cfmt_indent_initialize(CFmtIndentState *state, CFmtIndentStack *stack, unsigned indent,
                            unsigned starting_column, unsigned newlines_before) {
    *state = (CFmtIndentState){
        .Column = starting_column && !newlines_before ? starting_column : indent, .FirstIndent = indent,
    };
    array_clear(stack);
    cfmt_indent_stack_push(stack, cfmt_indent_frame(NULL, indent, indent, false, false));
}

static int compare_frame(const CFmtIndentFrame *left, const CFmtIndentFrame *right) {
    if (left->Indent != right->Indent) return left->Indent < right->Indent ? -1 : 1;
    if (left->LastSpace != right->LastSpace) return left->LastSpace < right->LastSpace ? -1 : 1;
    if (left->NestedBlockIndent != right->NestedBlockIndent) return left->NestedBlockIndent < right->NestedBlockIndent ? -1 : 1;
    if (left->FirstLessLess != right->FirstLessLess) return left->FirstLessLess < right->FirstLessLess ? -1 : 1;
    if (left->IsAligned != right->IsAligned) return left->IsAligned ? -1 : 1;
    if (left->BreakBeforeClosingBrace != right->BreakBeforeClosingBrace) return left->BreakBeforeClosingBrace ? -1 : 1;
    if (left->QuestionColumn != right->QuestionColumn) return left->QuestionColumn < right->QuestionColumn ? -1 : 1;
    if (left->AvoidBinPacking != right->AvoidBinPacking) return left->AvoidBinPacking ? -1 : 1;
    if (left->BreakBeforeParameter != right->BreakBeforeParameter) return left->BreakBeforeParameter ? -1 : 1;
    if (left->NoLineBreak != right->NoLineBreak) return left->NoLineBreak ? -1 : 1;
    if (left->LastOperatorWrapped != right->LastOperatorWrapped) return left->LastOperatorWrapped ? -1 : 1;
    if (left->ColonPos != right->ColonPos) return left->ColonPos < right->ColonPos ? -1 : 1;
    if (left->StartOfFunctionCall != right->StartOfFunctionCall) return left->StartOfFunctionCall < right->StartOfFunctionCall ? -1 : 1;
    if (left->StartOfArraySubscripts != right->StartOfArraySubscripts) return left->StartOfArraySubscripts < right->StartOfArraySubscripts ? -1 : 1;
    if (left->CallContinuation != right->CallContinuation) return left->CallContinuation < right->CallContinuation ? -1 : 1;
    if (left->VariablePos != right->VariablePos) return left->VariablePos < right->VariablePos ? -1 : 1;
    if (left->ContainsLineBreak != right->ContainsLineBreak) return left->ContainsLineBreak ? -1 : 1;
    if (left->ContainsUnwrappedBuilder != right->ContainsUnwrappedBuilder) return left->ContainsUnwrappedBuilder ? -1 : 1;
    if (left->NestedBlockInlined != right->NestedBlockInlined) return left->NestedBlockInlined ? -1 : 1;
    if (left->IsChainedConditional != right->IsChainedConditional) return left->IsChainedConditional ? -1 : 1;
    if (left->IsWrappedConditional != right->IsWrappedConditional) return left->IsWrappedConditional ? -1 : 1;
    if (left->UnindentOperator != right->UnindentOperator) return left->UnindentOperator ? -1 : 1;
    return 0;
}

bool cfmt_indent_state_less(const CFmtIndentState *left, const CFmtIndentState *right,
                            const CFmtIndentStack *left_stack, const CFmtIndentStack *right_stack) {
    if (left->Column != right->Column) return left->Column < right->Column;
    if (left->NoContinuation != right->NoContinuation) return left->NoContinuation;
    if (left->StartOfLineLevel != right->StartOfLineLevel) return left->StartOfLineLevel < right->StartOfLineLevel;
    if (left->LowestLevelOnLine != right->LowestLevelOnLine) return left->LowestLevelOnLine < right->LowestLevelOnLine;
    if (left->StartOfStringLiteral != right->StartOfStringLiteral) return left->StartOfStringLiteral < right->StartOfStringLiteral;
    if (left->IgnoreStackForComparison || right->IgnoreStackForComparison) return false;
    size_t count = left_stack->len < right_stack->len ? left_stack->len : right_stack->len;
    for (size_t i = 0; i < count; ++i) {
        int result = compare_frame(&left_stack->items[i], &right_stack->items[i]);
        if (result) return result < 0;
    }
    return left_stack->len < right_stack->len;
}

static unsigned spelling_column(StrView source, size_t offset) {
    size_t start = offset;
    while (start && source.ptr[start - 1] != '\n') --start;
    return (unsigned)(offset - start + 1);
}

unsigned cfmt_indent_implicit_column(StrView source, unsigned column, size_t start, size_t end, bool multiline) {
    unsigned end_column = spelling_column(source, end);
    if (multiline) return end_column;
    return column + end_column - spelling_column(source, start);
}

unsigned cfmt_indent_directive_limit(unsigned limit, bool directive) {
    return limit - (directive ? 2u : 0u);
}
