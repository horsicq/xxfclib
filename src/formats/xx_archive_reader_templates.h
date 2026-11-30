/* Internal typed lifecycle body templates. Declarations stay at use sites. */
#ifndef XX_ARCHIVE_READER_TEMPLATES_H
#define XX_ARCHIVE_READER_TEMPLATES_H

/* Typed allocation: initialize only after allocation succeeds. */
#define XX_ARCHIVE_CREATE_BODY(Type, object, init_fn, device, base) \
    { Type *object = (Type *)xx_mem_alloc(sizeof(*object)); \
      if (object) init_fn(object, device, base); \
      return object; }

/* S4/S10 archive ownership: null guard, one typed destroy, one deallocation. */
#define XX_ARCHIVE_FREE_BODY(object, destroy_fn) \
    { if (!object) return; \
      destroy_fn(object); \
      xx_mem_free(object); }

/* Close directly: xx_format_destroy would recurse through the destroy callback. */
#define XX_ARCHIVE_DESTROY_BODY(object) \
    { if (!object) return; \
      if (object->format.close) object->format.close(&object->format); \
      xx_format_cleanup_extra_parameters(&object->format); \
      object->number_of_records = 0U; }

/* Batch 12 S6/S14: callbacks must share stem; keep the explicit final setup
 * (destroy binding and/or member sentinel) at the original declaration. */
#define XX_ARCHIVE_INIT_BODY(object, device_arg, base_arg, endian_arg, type_arg, mime_arg, extension_arg, stem, extra_setup) \
    { \
        if (!object) return; \
        xx_mem_zero(object, sizeof(*object)); \
        xx_format_init(&object->format, device_arg, base_arg); \
        object->format.endian = endian_arg; \
        object->format.file_type = type_arg; \
        object->format.format_type = XX_TYPE_ARCHIVE; \
        object->format.is_archive = true; \
        xx_format_set_mime_type(&object->format, mime_arg); \
        xx_format_set_extension(&object->format, extension_arg); \
        object->format.check_is_valid = stem ## _check_is_valid; \
        object->format.handle_base_info = stem ## _handle_base_info; \
        object->format.get_format_size = stem ## _get_format_size; \
        object->format.get_number_of_archive_records = stem ## _get_number_of_archive_records; \
        object->format.create_archive_records_reading = stem ## _create_archive_records_reading; \
        object->format.get_current_archive_record = stem ## _get_current_archive_record; \
        object->format.unpack_current_archive_record = stem ## _unpack_current_archive_record; \
        object->format.archive_record_move_to_next = stem ## _archive_record_move_to_next; \
        object->format.free_archive_records_reading = stem ## _free_archive_records_reading; \
        extra_setup \
    }

/* BEGIN B13 S17 */
/* Sole body statement; the original declaration and callback types stay at the use site. */
#define XX_ARCHIVE_STREAM_FREE_BODY(Stream) \
    { \
        Stream *stream = (Stream *)pointer; \
        size_t index; \
        if (!stream) return; \
        for (index = 0U; index < stream->count; ++index) { \
            xx_str_free(stream->items[index].name); \
        } \
        xx_mem_free(stream->items); \
        xx_mem_free(stream); \
    }
/* END B13 S17 */

/* BEGIN B13 S18 */
/* Sole body statement; the original declaration and callback types stay at the use site. */
#define XX_ARCHIVE_VALID_BODY(Stream, Parse, Free) \
    { \
        Stream *stream; \
        if (!self || (pd && xx_pd_is_stopped(pd))) return false; \
        stream = Parse(self, pd); \
        if (!stream) return false; \
        Free(stream); \
        return true; \
    }
/* END B13 S18 */

/* BEGIN B13 S11 */
/* Sole body statement; the original declaration and callback types stay at the use site. */
#define XX_ARCHIVE_HANDLE_BASE_BODY(Owner, Stream, Parse, Free) \
    { \
        Owner *archive = (Owner *)self; \
        Stream *stream; \
        if (!self || (pd && xx_pd_is_stopped(pd))) return false; \
        self->base_info_handled = true; \
        stream = Parse(self, pd); \
        if (!stream) { \
            self->is_valid = false; \
            self->format_size = 0; \
            return false; \
        } \
        self->is_valid = true; \
        self->format_size = stream->archive_size; \
        self->number_of_archive_records = stream->count; \
        archive->number_of_records = stream->count; \
        Free(stream); \
        return true; \
    }
/* END B13 S11 */

/* BEGIN B13 S7 */
/* Sole body statement; the original declaration and callback types stay at the use site. */
#define XX_ARCHIVE_RECORDS_CREATE_BODY(Stream, Parse, Free, SetRecord) \
    { \
        Stream *stream; \
        xx_archive_record_state *state; \
        if (!self || !self->device) return NULL; \
        stream = Parse(self, pd); \
        if (!stream) return NULL; \
        state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state)); \
        if (!state) { \
            Free(stream); \
            return NULL; \
        } \
        xx_archive_record_state_init(state, self); \
        state->internal_state = stream; \
        state->free_internal = Free; \
        state->total_records = (int64_t)stream->count; \
        if (!xx_format_append_options(&state->options, options) || (stream->count != 0U && !SetRecord(&state->current_record, &stream->items[0]))) { \
            xx_archive_record_state_free(state); \
            return NULL; \
        } \
        state->has_record = stream->count != 0U; \
        state->current_index = 0; \
        return state; \
    }
/* END B13 S7 */

/* BEGIN B13 S9 */
/* Sole body statement; the original declaration and callback types stay at the use site. */
#define XX_ARCHIVE_RECORDS_NEXT_BODY(Stream, SetRecord) \
    { \
        Stream *stream; \
        if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) { \
            return false; \
        } \
        stream = (Stream *)state->internal_state; \
        if (!stream || stream->index + 1U >= stream->count) { \
            xx_archive_record_cleanup(&state->current_record); \
            xx_archive_record_init(&state->current_record); \
            state->has_record = false; \
            return false; \
        } \
        ++stream->index; \
        ++state->current_index; \
        state->has_record = SetRecord(&state->current_record, &stream->items[stream->index]); \
        return state->has_record; \
    }
/* END B13 S9 */

#endif /* XX_ARCHIVE_READER_TEMPLATES_H */
