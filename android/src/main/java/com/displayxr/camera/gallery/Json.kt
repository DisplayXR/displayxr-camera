// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
//
// A small JSON reader and string writer for the gallery protocol. Plain JVM (no
// android.*, no org.json) so the protocol and the client are host-tested with
// JUnit. Values: Map<String, Any?>, List<Any?>, String, Double, Boolean, null.

package com.displayxr.camera.gallery

internal object Json {
    class ParseException(msg: String) : Exception(msg)

    fun parse(text: String): Any? {
        val p = Parser(text)
        p.ws()
        val v = p.value(0)
        p.ws()
        if (p.i != text.length) throw ParseException("trailing data at ${p.i}")
        return v
    }

    /** The top-level object, or null when [text] is not a JSON object. */
    fun obj(text: String?): Map<String, Any?>? = try {
        @Suppress("UNCHECKED_CAST")
        if (text == null) null else parse(text) as? Map<String, Any?>
    } catch (_: ParseException) {
        null
    }

    fun quote(s: String): String {
        val o = StringBuilder(s.length + 2).append('"')
        for (c in s) {
            when {
                c == '"' -> o.append("\\\"")
                c == '\\' -> o.append("\\\\")
                c == '\n' -> o.append("\\n")
                c == '\r' -> o.append("\\r")
                c == '\t' -> o.append("\\t")
                c < ' ' -> o.append(String.format("\\u%04x", c.code))
                else -> o.append(c)
            }
        }
        return o.append('"').toString()
    }

    private class Parser(val s: String) {
        var i = 0

        fun ws() {
            while (i < s.length && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++
        }

        fun value(depth: Int): Any? {
            if (depth > 32) throw ParseException("too deep")
            if (i >= s.length) throw ParseException("unexpected end")
            return when (s[i]) {
                '{' -> obj(depth)
                '[' -> arr(depth)
                '"' -> str()
                't' -> lit("true", true)
                'f' -> lit("false", false)
                'n' -> lit("null", null)
                else -> num()
            }
        }

        fun lit(w: String, v: Any?): Any? {
            if (!s.startsWith(w, i)) throw ParseException("bad literal at $i")
            i += w.length
            return v
        }

        fun num(): Double {
            val st = i
            while (i < s.length && (s[i].isDigit() || s[i] in "+-.eE")) i++
            return s.substring(st, i).toDoubleOrNull() ?: throw ParseException("bad number at $st")
        }

        fun str(): String {
            i++ // opening quote
            val o = StringBuilder()
            while (true) {
                if (i >= s.length) throw ParseException("unterminated string")
                val c = s[i++]
                when {
                    c == '"' -> return o.toString()
                    c == '\\' -> {
                        if (i >= s.length) throw ParseException("bad escape")
                        when (val e = s[i++]) {
                            '"', '\\', '/' -> o.append(e)
                            'b' -> o.append('\b')
                            'f' -> o.append('\u000c')
                            'n' -> o.append('\n')
                            'r' -> o.append('\r')
                            't' -> o.append('\t')
                            'u' -> {
                                if (i + 4 > s.length) throw ParseException("bad \\u escape")
                                o.append(s.substring(i, i + 4).toIntOrNull(16)?.toChar() ?: throw ParseException("bad \\u escape"))
                                i += 4
                            }
                            else -> throw ParseException("bad escape \\$e")
                        }
                    }
                    else -> o.append(c)
                }
            }
        }

        fun obj(depth: Int): Map<String, Any?> {
            i++
            val m = LinkedHashMap<String, Any?>()
            ws()
            if (i < s.length && s[i] == '}') { i++; return m }
            while (true) {
                ws()
                if (i >= s.length || s[i] != '"') throw ParseException("expected a key at $i")
                val k = str()
                ws()
                if (i >= s.length || s[i] != ':') throw ParseException("expected ':' at $i")
                i++
                ws()
                m[k] = value(depth + 1)
                ws()
                if (i >= s.length) throw ParseException("unterminated object")
                if (s[i] == ',') { i++; continue }
                if (s[i] == '}') { i++; return m }
                throw ParseException("expected ',' or '}' at $i")
            }
        }

        fun arr(depth: Int): List<Any?> {
            i++
            val l = ArrayList<Any?>()
            ws()
            if (i < s.length && s[i] == ']') { i++; return l }
            while (true) {
                ws()
                l.add(value(depth + 1))
                ws()
                if (i >= s.length) throw ParseException("unterminated array")
                if (s[i] == ',') { i++; continue }
                if (s[i] == ']') { i++; return l }
                throw ParseException("expected ',' or ']' at $i")
            }
        }
    }
}
