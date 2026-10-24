#pragma once
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <vector>

extern "C" {
#include "jpeglib.h"
#include "jerror.h"
}

namespace fd {

struct JErr {
    jpeg_error_mgr pub;
    jmp_buf jump;
    bool truncated = false;
    char msg[JMSG_LENGTH_MAX];
};

inline void j_exit(j_common_ptr c)
{
    JErr* e = (JErr*)c->err;
    (*c->err->format_message)(c, e->msg);
    longjmp(e->jump, 1);
}

inline void j_emit(j_common_ptr c, int level)
{
    JErr* e = (JErr*)c->err;
    if (level < 0 && c->err->msg_code == JWRN_JPEG_EOF)
        e->truncated = true;
}

inline void j_output(j_common_ptr) {}

inline void j_errors(JErr& err)
{
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
}

struct JDst {
    jpeg_destination_mgr pub;
    std::vector<uint8_t>* out;
    JOCTET buf[4096];
};

inline void d_init(j_compress_ptr c)
{
    JDst* d = (JDst*)c->dest;
    d->out->clear();
    d->pub.next_output_byte = d->buf;
    d->pub.free_in_buffer = sizeof d->buf;
}

inline boolean d_empty(j_compress_ptr c)
{
    JDst* d = (JDst*)c->dest;
    d->out->insert(d->out->end(), d->buf, d->buf + sizeof d->buf);
    d->pub.next_output_byte = d->buf;
    d->pub.free_in_buffer = sizeof d->buf;
    return TRUE;
}

inline void d_term(j_compress_ptr c)
{
    JDst* d = (JDst*)c->dest;
    d->out->insert(d->out->end(), d->buf, d->buf + (sizeof d->buf - d->pub.free_in_buffer));
}

inline void d_attach(jpeg_compress_struct& e, JDst& dst, std::vector<uint8_t>& out)
{
    dst.out = &out;
    dst.pub.init_destination = d_init;
    dst.pub.empty_output_buffer = d_empty;
    dst.pub.term_destination = d_term;
    e.dest = &dst.pub;
}

struct JMem {
    jpeg_source_mgr pub;
    JOCTET eoi[2];
};

inline void m_init(j_decompress_ptr) {}

inline boolean m_fill(j_decompress_ptr c)
{
    JMem* m = (JMem*)c->src;
    WARNMS(c, JWRN_JPEG_EOF);
    m->eoi[0] = 0xFF;
    m->eoi[1] = JPEG_EOI;
    m->pub.next_input_byte = m->eoi;
    m->pub.bytes_in_buffer = 2;
    return TRUE;
}

inline void m_skip(j_decompress_ptr c, long n)
{
    JMem* m = (JMem*)c->src;
    if (n <= 0)
        return;
    if ((size_t)n > m->pub.bytes_in_buffer) {
        m_fill(c);
        return;
    }
    m->pub.next_input_byte += n;
    m->pub.bytes_in_buffer -= (size_t)n;
}

inline void m_term(j_decompress_ptr) {}

inline void m_attach(jpeg_decompress_struct& c, JMem& m, const uint8_t* data, size_t n)
{
    m.pub.init_source = m_init;
    m.pub.fill_input_buffer = m_fill;
    m.pub.skip_input_data = m_skip;
    m.pub.resync_to_restart = jpeg_resync_to_restart;
    m.pub.term_source = m_term;
    m.pub.next_input_byte = data;
    m.pub.bytes_in_buffer = n;
    c.src = &m.pub;
}

}
