#include "sql_lsp_schema.h"

SqlSchemaObject *sql_schema_object_append(SqlSchemaObjects *objects, SqlSchemaObjectFields fields,
                                          StrView name, StrView table, StrView module, StrView sql,
                                          StrView origin, StrView uri) {
    SqlSchemaObject object = {
        .fields = fields, .name = str_from(name), .table = str_from(table), .module = str_from(module),
        .sql = str_from(sql), .origin = str_from(origin), .uri = str_from(uri),
    };
    array_push(objects, object);
    return &array_last(objects);
}

void sql_schema_column_append(SqlSchemaColumns *columns, SqlSchemaColumnFields fields,
                              StrView name, StrView type, StrView uri) {
    SqlSchemaColumn column = {
        .fields = fields, .name = str_from(name), .type = str_from(type), .uri = str_from(uri),
    };
    array_push(columns, column);
}

void sql_schema_objects_free(SqlSchemaObjects *objects) {
    for (size_t i = 0; i < objects->len; ++i) {
        SqlSchemaObject *object = &objects->items[i];
        for (size_t j = 0; j < object->columns.len; ++j) {
            SqlSchemaColumn *column = &object->columns.items[j];
            str_free(&column->name);
            str_free(&column->type);
            str_free(&column->uri);
        }
        array_free(&object->columns);
        str_free(&object->name);
        str_free(&object->table);
        str_free(&object->module);
        str_free(&object->sql);
        str_free(&object->origin);
        str_free(&object->uri);
    }
    array_free(objects);
}
