// Copyright 2020-2021 Beken
#include "pal_err.h"

const char *reader_err_name(reader_err_t err)
{
    switch (err) {
    case READER_OK:                return "OK";
    case READER_FAIL:              return "FAIL";
    case READER_ERR_NO_MEM:        return "NO_MEM";
    case READER_ERR_INVALID_ARG:   return "INVALID_ARG";
    case READER_ERR_INVALID_STATE: return "INVALID_STATE";
    case READER_ERR_INVALID_SIZE:  return "INVALID_SIZE";
    case READER_ERR_INVALID_CRC:   return "INVALID_CRC";
    case READER_ERR_TIMEOUT:       return "TIMEOUT";
    case READER_ERR_NOT_FOUND:     return "NOT_FOUND";
    case READER_ERR_NOT_SUPPORTED: return "NOT_SUPPORTED";
    case READER_ERR_NOT_FINISHED:  return "NOT_FINISHED";
    default:                       return "UNKNOWN";
    }
}
