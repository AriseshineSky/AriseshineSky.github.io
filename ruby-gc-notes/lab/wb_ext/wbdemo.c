#include <ruby.h>

typedef struct { VALUE v; } wbdemo_t;

static void wbdemo_mark(void *p) { wbdemo_t *d = p; rb_gc_mark(d->v); }
static size_t wbdemo_size(const void *p) { return sizeof(wbdemo_t); }

static const rb_data_type_t wbdemo_type = {
    "WBDemo",
    { wbdemo_mark, RUBY_TYPED_DEFAULT_FREE, wbdemo_size, },
    0, 0, RUBY_TYPED_WB_PROTECTED
};

static VALUE wbdemo_alloc(VALUE klass) {
    wbdemo_t *d;
    VALUE obj = TypedData_Make_Struct(klass, wbdemo_t, &wbdemo_type, d);
    d->v = Qnil;
    return obj;
}

/* set_barrier：正确写法，槽位写入与写屏障一体 */
static VALUE wbdemo_set_barrier(VALUE self, VALUE v) {
    wbdemo_t *d;
    TypedData_Get_Struct(self, wbdemo_t, &wbdemo_type, d);
    RB_OBJ_WRITE(self, &d->v, v);
    return v;
}

/* set_raw：错误写法，裸赋值、没有屏障（C 扩展最容易犯的 bug） */
static VALUE wbdemo_set_raw(VALUE self, VALUE v) {
    wbdemo_t *d;
    TypedData_Get_Struct(self, wbdemo_t, &wbdemo_type, d);
    d->v = v;
    return v;
}

static VALUE wbdemo_get(VALUE self) {
    wbdemo_t *d;
    TypedData_Get_Struct(self, wbdemo_t, &wbdemo_type, d);
    return d->v;
}

void Init_wbdemo(void) {
    VALUE m = rb_define_module("WBDemo");
    VALUE c = rb_define_class_under(m, "Box", rb_cObject);
    rb_define_alloc_func(c, wbdemo_alloc);
    rb_define_method(c, "set_barrier", wbdemo_set_barrier, 1);
    rb_define_method(c, "set_raw", wbdemo_set_raw, 1);
    rb_define_method(c, "get", wbdemo_get, 0);
}
