    PYTHON_NODE_KIND(Module, MODULE)
    // Statements
    PYTHON_NODE_KIND(FunctionDef, FUNCTION_DEF)  // `is_async` distinguishes `async def`
    PYTHON_NODE_KIND(ClassDef, CLASS_DEF)
    PYTHON_NODE_KIND(Return, RETURN)
    PYTHON_NODE_KIND(Delete, DELETE)
    PYTHON_NODE_KIND(Assign, ASSIGN)     // targets[], kids[0] = value
    PYTHON_NODE_KIND(AugAssign, AUG_ASSIGN)  // targets[0], name = op text ("+="), kids[0] = value
    PYTHON_NODE_KIND(AnnAssign, ANN_ASSIGN)  // targets[0], kids[0] = annotation, kids[1] = value (optional)
    PYTHON_NODE_KIND(For, FOR)        // targets[], kids[0] = iterable, body, orelse
    PYTHON_NODE_KIND(While, WHILE)      // kids[0] = test, body, orelse
    PYTHON_NODE_KIND(If, IF)         // kids[0] = test, body, orelse
    PYTHON_NODE_KIND(With, WITH)       // kids[] = WithItem, body
    PYTHON_NODE_KIND(WithItem, WITH_ITEM)   // kids[0] = context expression, targets[0] = optional `as` target
    PYTHON_NODE_KIND(Raise, RAISE)      // kids[0] = exception (optional), kids[1] = `from` value (optional)
    PYTHON_NODE_KIND(Try, TRY)        // body, handlers, orelse, finalbody
    PYTHON_NODE_KIND(ExceptHandler, EXCEPT_HANDLER)  // kids[0] = type (optional), name = bound name, body
    PYTHON_NODE_KIND(Assert, ASSERT)         // kids[0] = test, kids[1] = message (optional)
    PYTHON_NODE_KIND(Import, IMPORT)         // kids[] = Alias
    PYTHON_NODE_KIND(ImportFrom, IMPORT_FROM)     // name = module (dots included), kids[] = Alias
    PYTHON_NODE_KIND(Alias, ALIAS)          // name = imported name (`*` for a star import), str_value = `as` name
    PYTHON_NODE_KIND(Global, GLOBAL)         // kids[] = Name
    PYTHON_NODE_KIND(Nonlocal, NONLOCAL)       // kids[] = Name
    PYTHON_NODE_KIND(ExprStmt, EXPR_STMT)       // kids[0] = expression
    PYTHON_NODE_KIND(Pass, PASS)
    PYTHON_NODE_KIND(Break, BREAK)
    PYTHON_NODE_KIND(Continue, CONTINUE)
    PYTHON_NODE_KIND(Match, MATCH)      // kids[0] = subject, body = Case nodes
    PYTHON_NODE_KIND(Case, CASE)       // kids[0] = pattern, kids[1] = guard (optional), targets[] = captures, body
    PYTHON_NODE_KIND(TypeAlias, TYPE_ALIAS)  // PEP 695 `type X = ...`: name, kids[0] = value
    // Expressions
    PYTHON_NODE_KIND(BoolOp, BOOL_OP)     // name = "and"/"or", kids[]
    PYTHON_NODE_KIND(BinOp, BIN_OP)      // name = operator text, kids[0], kids[1]
    PYTHON_NODE_KIND(UnaryOp, UNARY_OP)    // name = operator text, kids[0]
    PYTHON_NODE_KIND(Compare, COMPARE)    // kids[0] = left, then one kid per comparator; name = ops joined by ' '
    PYTHON_NODE_KIND(Lambda, LAMBDA)     // params, kids[0] = body
    PYTHON_NODE_KIND(IfExp, IF_EXP)      // kids[0] = body, kids[1] = test, kids[2] = orelse
    PYTHON_NODE_KIND(Dict, DICT)       // kids[] alternating key, value (a `**expr` entry has a null key slot)
    PYTHON_NODE_KIND(Set, SET)        // kids[]
    PYTHON_NODE_KIND(List, LIST)       // kids[]
    PYTHON_NODE_KIND(Tuple, TUPLE)      // kids[]
    PYTHON_NODE_KIND(ListComp, LIST_COMP)   // kids[0] = element, kids[1..] = Comprehension
    PYTHON_NODE_KIND(SetComp, SET_COMP)
    PYTHON_NODE_KIND(DictComp, DICT_COMP)       // kids[0] = key, kids[1] = value, kids[2..] = Comprehension
    PYTHON_NODE_KIND(GeneratorExp, GENERATOR_EXP)   // kids[0] = element, kids[1..] = Comprehension
    PYTHON_NODE_KIND(Comprehension, COMPREHENSION)  // targets[], kids[0] = iterable, kids[1..] = conditions
    PYTHON_NODE_KIND(Await, AWAIT)          // kids[0]
    PYTHON_NODE_KIND(Yield, YIELD)          // kids[0] (optional)
    PYTHON_NODE_KIND(YieldFrom, YIELD_FROM)      // kids[0]
    PYTHON_NODE_KIND(Call, CALL)           // kids[0] = callee, kids[1..] = Arg/Keyword nodes
    PYTHON_NODE_KIND(Keyword, KEYWORD)        // name = keyword name ("" for `**kwargs`), kids[0] = value
    PYTHON_NODE_KIND(Attribute, ATTRIBUTE)      // kids[0] = value, name = attribute
    PYTHON_NODE_KIND(Subscript, SUBSCRIPT)      // kids[0] = value, kids[1] = index
    PYTHON_NODE_KIND(Slice, SLICE)          // kids[] = lower/upper/step, any of them possibly a Placeholder
    PYTHON_NODE_KIND(Starred, STARRED)        // name = "*" or "**", kids[0]
    PYTHON_NODE_KIND(Name, NAME)           // name = identifier
    PYTHON_NODE_KIND(Number, NUMBER)         // name = literal text
    PYTHON_NODE_KIND(Str, STR)            // name = raw literal text (all concatenated pieces), str_value = decoded text
    PYTHON_NODE_KIND(FString, F_STRING)        // like Str; kids[] = the parsed `{...}` interpolations
    PYTHON_NODE_KIND(Constant, CONSTANT)       // name = "None"/"True"/"False"/"..."
    PYTHON_NODE_KIND(NamedExpr, NAMED_EXPR)      // walrus: targets[0] = name, kids[0] = value
    PYTHON_NODE_KIND(Params, PARAMS)         // kids[] = Param
    PYTHON_NODE_KIND(Param, PARAM)          // name = parameter name, str_value = "*"/"**"/"/"/"", kids[0] = annotation, kids[1] = default
                    // (an annotation-less parameter with a default carries a Placeholder in kids[0])
    PYTHON_NODE_KIND(Placeholder, PLACEHOLDER)    // an omitted slot (empty slice bound) or an unparsable expression
