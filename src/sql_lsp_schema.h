#ifndef MEP_SQL_LSP_SCHEMA_H
#define MEP_SQL_LSP_SCHEMA_H

#include "sql_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SqlSchemaObjectKind {
    SQL_SCHEMA_TABLE, SQL_SCHEMA_VIEW, SQL_SCHEMA_INDEX, SQL_SCHEMA_TRIGGER, SQL_SCHEMA_VIRTUAL_TABLE,
    SQL_SCHEMA_NO_OBJECT,
} SqlSchemaObjectKind;

typedef struct SqlSchemaColumnFields {
    SqlByteRange range;
    bool primary_key, not_null, hidden, generated, has_range;
    int decl_tok, added_at, dropped_at;
} SqlSchemaColumnFields;

#define SQL_SCHEMA_COLUMN_FIELDS_INIT {{0, 0, 0, 0}, false, false, false, false, false, -1, -1, -1}

typedef struct SqlSchemaObjectFields {
    SqlSchemaObjectKind kind;
    SqlByteRange range;
    bool columns_known, without_rowid, has_range, redeclared;
    int decl_tok;
} SqlSchemaObjectFields;

#define SQL_SCHEMA_OBJECT_FIELDS_INIT {SQL_SCHEMA_TABLE, {0, 0, 0, 0}, true, false, false, false, -1}

typedef struct SqlSchemaColumn {
    SqlSchemaColumnFields fields;
    Str name, type, uri;
} SqlSchemaColumn;

typedef ARRAY(SqlSchemaColumn) SqlSchemaColumns;

typedef struct SqlSchemaObject {
    SqlSchemaObjectFields fields;
    Str name, table, module, sql, origin, uri;
    SqlSchemaColumns columns;
} SqlSchemaObject;

typedef ARRAY(SqlSchemaObject) SqlSchemaObjects;

SqlSchemaObject *sql_schema_object_append(SqlSchemaObjects *objects, SqlSchemaObjectFields fields,
                                          StrView name, StrView table, StrView module, StrView sql,
                                          StrView origin, StrView uri);
void sql_schema_column_append(SqlSchemaColumns *columns, SqlSchemaColumnFields fields,
                              StrView name, StrView type, StrView uri);
void sql_schema_objects_free(SqlSchemaObjects *objects);

#ifdef __cplusplus
}
#endif

#endif
