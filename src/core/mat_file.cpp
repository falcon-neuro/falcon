#pragma once
#include <hdf5.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Writes a .mat file of MATLAB's version 7.3 whose matrices grow by rows. Such a file is an HDF5
// file with two additions: 512 bytes ahead of it, by which MATLAB knows its own format, and
// attributes that name each variable's MATLAB class. HDF5 lists a matrix's dimensions in the
// opposite order to MATLAB, so MATLAB's rows × columns is a dataset of columns × rows.

// What HDF5 says went wrong on this thread, at its most specific, which holds the system's own
// reason, e.g. a full disk. Any later call of HDF5, also one that closes something, forgets it.
[[nodiscard]] inline std::string hdf5_failure_reason() {
    std::string reason = "HDF5 gave no reason";
    static_cast<void>(H5Ewalk2(
        H5E_DEFAULT, H5E_WALK_UPWARD,
        [](unsigned int depth, const H5E_error2_t* error, void* reason_address) -> herr_t {
            if (depth == 0 && error->desc != nullptr) {
                *static_cast<std::string*>(reason_address) = error->desc;
            }
            return 0;
        },
        &reason));
    return reason;
}

// HDF5 reports a failure of any of its calls as a negative number.
inline void check_hdf5_call(std::int64_t result, std::string_view what_it_does) {
    if (result < 0) {
        throw std::runtime_error(std::format("can't {}: {}", what_it_does, hdf5_failure_reason()));
    }
}

// Something HDF5 opened, closed when this is destroyed.
class Hdf5Handle {
public:
    using CloseFunction = herr_t (*)(hid_t);

    Hdf5Handle(hid_t identifier, CloseFunction close_function, std::string_view what_opened_it)
        : identifier_(identifier), close_function_(close_function) {
        check_hdf5_call(identifier_, what_opened_it);
    }

    ~Hdf5Handle() {
        if (identifier_ >= 0) {
            static_cast<void>(close_function_(identifier_));
        }
    }

    Hdf5Handle(const Hdf5Handle&) = delete;
    Hdf5Handle& operator=(const Hdf5Handle&) = delete;
    Hdf5Handle(Hdf5Handle&&) = delete;
    Hdf5Handle& operator=(Hdf5Handle&&) = delete;

    [[nodiscard]] hid_t get() const { return identifier_; }

    // Closing can be what writes the last data, so it can fail, which the destructor can't tell.
    void close(std::string_view what_it_does) {
        check_hdf5_call(close_function_(std::exchange(identifier_, H5I_INVALID_HID)), what_it_does);
    }

private:
    hid_t identifier_;
    CloseFunction close_function_;
};

// Whether MATLAB can hold a variable of this name. 63 letters is the limit of every version that
// reads these files; newer ones take more.
[[nodiscard]] constexpr bool is_matlab_variable_name(std::string_view name) {
    constexpr std::size_t longest_name = 63;
    constexpr std::array<std::string_view, 20> keywords{
        "break",      "case",   "catch",    "classdef", "continue", "else",      "elseif",
        "end",        "for",    "function", "global",   "if",       "otherwise", "parfor",
        "persistent", "return", "spmd",     "switch",   "try",      "while",
    };
    const auto is_letter = [](char character) {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
    };
    const auto is_letter_digit_or_underscore = [&is_letter](char character) {
        return is_letter(character) || (character >= '0' && character <= '9') || character == '_';
    };
    return !name.empty() && name.size() <= longest_name && is_letter(name.front()) &&
           std::ranges::all_of(name, is_letter_digit_or_underscore) &&
           !std::ranges::contains(keywords, name);
}

enum class MatType : std::uint8_t { Logical, U8, U16, U32, U64, I8, I16, I32, I64, F32, F64 };

[[nodiscard]] inline hid_t hdf5_type_of(MatType type) {
    switch (type) {
        case MatType::Logical:
        case MatType::U8:
            return H5T_NATIVE_UINT8;
        case MatType::U16:
            return H5T_NATIVE_UINT16;
        case MatType::U32:
            return H5T_NATIVE_UINT32;
        case MatType::U64:
            return H5T_NATIVE_UINT64;
        case MatType::I8:
            return H5T_NATIVE_INT8;
        case MatType::I16:
            return H5T_NATIVE_INT16;
        case MatType::I32:
            return H5T_NATIVE_INT32;
        case MatType::I64:
            return H5T_NATIVE_INT64;
        case MatType::F32:
            return H5T_NATIVE_FLOAT;
        case MatType::F64:
            return H5T_NATIVE_DOUBLE;
    }
    std::unreachable();
}

[[nodiscard]] constexpr std::string_view matlab_class_of(MatType type) {
    switch (type) {
        case MatType::Logical:
            return "logical";
        case MatType::U8:
            return "uint8";
        case MatType::U16:
            return "uint16";
        case MatType::U32:
            return "uint32";
        case MatType::U64:
            return "uint64";
        case MatType::I8:
            return "int8";
        case MatType::I16:
            return "int16";
        case MatType::I32:
            return "int32";
        case MatType::I64:
            return "int64";
        case MatType::F32:
            return "single";
        case MatType::F64:
            return "double";
    }
    std::unreachable();
}

namespace mat_file_detail {

inline void write_attribute(hid_t dataset, const char* name, hid_t type, const void* value) {
    const Hdf5Handle space(H5Screate(H5S_SCALAR), H5Sclose, "describe an attribute");
    Hdf5Handle attribute(H5Acreate2(dataset, name, type, space.get(), H5P_DEFAULT, H5P_DEFAULT),
                         H5Aclose, "create an attribute");
    check_hdf5_call(H5Awrite(attribute.get(), type, value), "write an attribute");
    attribute.close("finish an attribute");
}

inline void write_matlab_class(hid_t dataset, MatType type) {
    const std::string_view class_name = matlab_class_of(type);
    const Hdf5Handle text_type(H5Tcopy(H5T_C_S1), H5Tclose, "describe a text");
    check_hdf5_call(H5Tset_size(text_type.get(), class_name.size()), "set a text's length");
    write_attribute(dataset, "MATLAB_class", text_type.get(), class_name.data());
    if (type == MatType::Logical) {
        // MATLAB keeps a logical as a uint8, and reads it as one without this.
        const std::int32_t logical_mark = 1;
        write_attribute(dataset, "MATLAB_int_decode", H5T_NATIVE_INT32, &logical_mark);
    }
}

}  // namespace mat_file_detail

struct MatMatrixLayout {
    std::string name;
    MatType type = MatType::F64;
    std::size_t columns = 0;
    // The file holds this many rows together. Rows appended that many at a time are written
    // straight to it; fewer are first gathered by HDF5.
    std::size_t rows_per_chunk = 0;
};

// One matrix of a MatFile, which starts without rows.
class MatMatrix {
public:
    MatMatrix(hid_t file, MatMatrixLayout layout)
        : file_(file),
          layout_(std::move(layout)),
          value_bytes_(H5Tget_size(hdf5_type_of(layout_.type))),
          dataset_(create_dataset(file_, layout_), H5Dclose,
                   std::format("create the variable {}", layout_.name)) {
        mat_file_detail::write_matlab_class(dataset_.get(), layout_.type);
    }

    // values holds whole rows, one after another. If this throws, the matrix keeps the rows it had.
    void append_rows(std::span<const std::byte> values) {
        const std::size_t row_bytes = layout_.columns * value_bytes_;
        if (values.size() % row_bytes != 0) {
            throw std::logic_error(
                std::format("{} bytes are not whole rows of {}", values.size(), layout_.name));
        }
        const std::size_t new_rows = values.size() / row_bytes;
        if (new_rows == 0) {
            return;
        }
        transpose(values, new_rows);

        const std::string what_it_does = std::format("write to the variable {}", layout_.name);
        check_hdf5_call(resize(row_count_ + new_rows), what_it_does);
        try {
            write_transposed(new_rows, what_it_does);
        } catch (...) {
            // The rows added for these values would otherwise read as zeros that were recorded.
            static_cast<void>(resize(row_count_));
            throw;
        }
        row_count_ += new_rows;
    }

    void finish() {
        dataset_.close(std::format("finish the variable {}", layout_.name));
        if (row_count_ == 0) {
            replace_by_empty_variable();
        }
    }

private:
    using Dimensions = std::array<hsize_t, 2>;

    hid_t file_;
    MatMatrixLayout layout_;
    std::size_t value_bytes_;
    Hdf5Handle dataset_;
    std::size_t row_count_ = 0;
    std::vector<std::byte> transposed_values_;

    [[nodiscard]] static hid_t create_dataset(hid_t file, const MatMatrixLayout& layout) {
        if (layout.columns == 0 || layout.rows_per_chunk == 0) {
            throw std::logic_error(
                std::format("{} needs columns and rows in a chunk", layout.name));
        }
        const Dimensions dimensions{layout.columns, 0};
        const Dimensions largest_dimensions{layout.columns, H5S_UNLIMITED};
        const Dimensions chunk_dimensions{layout.columns, layout.rows_per_chunk};
        const Hdf5Handle space(
            H5Screate_simple(dimensions.size(), dimensions.data(), largest_dimensions.data()),
            H5Sclose, "describe a matrix");
        const Hdf5Handle creation(H5Pcreate(H5P_DATASET_CREATE), H5Pclose, "describe a variable");
        check_hdf5_call(
            H5Pset_chunk(creation.get(), chunk_dimensions.size(), chunk_dimensions.data()),
            "set a variable's chunks");
        const hid_t dataset = H5Dcreate2(file, layout.name.c_str(), hdf5_type_of(layout.type),
                                         space.get(), H5P_DEFAULT, creation.get(), H5P_DEFAULT);
        check_hdf5_call(dataset, std::format("create the variable {}", layout.name));
        return dataset;
    }

    // From row after row to column after column, MATLAB's order.
    void transpose(std::span<const std::byte> values, std::size_t rows) {
        transposed_values_.resize(values.size());
        for (std::size_t column = 0; column < layout_.columns; ++column) {
            for (std::size_t row = 0; row < rows; ++row) {
                std::memcpy(&transposed_values_[((column * rows) + row) * value_bytes_],
                            &values[((row * layout_.columns) + column) * value_bytes_],
                            value_bytes_);
            }
        }
    }

    [[nodiscard]] herr_t resize(std::size_t rows) {
        const Dimensions dimensions{layout_.columns, rows};
        return H5Dset_extent(dataset_.get(), dimensions.data());
    }

    // Writes the transposed values into the matrix's last rows.
    void write_transposed(std::size_t rows, std::string_view what_it_does) {
        const Dimensions first_place{0, row_count_};
        const Dimensions dimensions{layout_.columns, rows};
        const Hdf5Handle memory_space(
            H5Screate_simple(dimensions.size(), dimensions.data(), nullptr), H5Sclose,
            "describe the new rows");
        const Hdf5Handle file_space(H5Dget_space(dataset_.get()), H5Sclose, "describe a matrix");
        check_hdf5_call(H5Sselect_hyperslab(file_space.get(), H5S_SELECT_SET, first_place.data(),
                                            nullptr, dimensions.data(), nullptr),
                        "select the new rows");
        check_hdf5_call(H5Dwrite(dataset_.get(), hdf5_type_of(layout_.type), memory_space.get(),
                                 file_space.get(), H5P_DEFAULT, transposed_values_.data()),
                        what_it_does);
    }

    // MATLAB has a form of its own for a variable without values: its dimensions stand in their
    // place, and an attribute says so.
    void replace_by_empty_variable() {
        const std::string what_it_does = std::format("finish the empty variable {}", layout_.name);
        check_hdf5_call(H5Ldelete(file_, layout_.name.c_str(), H5P_DEFAULT), what_it_does);
        const std::array<std::uint64_t, 2> matlab_dimensions{0, layout_.columns};
        const std::array<hsize_t, 1> dimension_count{matlab_dimensions.size()};
        const Hdf5Handle space(
            H5Screate_simple(dimension_count.size(), dimension_count.data(), nullptr), H5Sclose,
            what_it_does);
        Hdf5Handle dataset(H5Dcreate2(file_, layout_.name.c_str(), H5T_NATIVE_UINT64, space.get(),
                                      H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT),
                           H5Dclose, what_it_does);
        check_hdf5_call(H5Dwrite(dataset.get(), H5T_NATIVE_UINT64, H5S_ALL, H5S_ALL, H5P_DEFAULT,
                                 matlab_dimensions.data()),
                        what_it_does);
        mat_file_detail::write_matlab_class(dataset.get(), layout_.type);
        const std::uint8_t empty_mark = 1;
        mat_file_detail::write_attribute(dataset.get(), "MATLAB_empty", H5T_NATIVE_UINT8,
                                         &empty_mark);
        dataset.close(what_it_does);
    }
};

// Every function throws a std::runtime_error when the file can't be written. Used by one thread.
class MatFile {
public:
    // The file must not exist yet.
    explicit MatFile(const std::filesystem::path& path)
        : file_(create_file(path), H5Fclose, "create the file") {
        write_matlab_header(path);
    }

    // The matrix lives as long as this file.
    [[nodiscard]] MatMatrix& add_matrix(MatMatrixLayout layout) {
        return *matrices_.emplace_back(std::make_unique<MatMatrix>(file_.get(), std::move(layout)));
    }

    void add_number(std::string name, double value) {
        MatMatrix number(file_.get(), {
                                          .name = std::move(name),
                                          .type = MatType::F64,
                                          .columns = 1,
                                          .rows_per_chunk = 1,
                                      });
        number.append_rows(std::as_bytes(std::span(&value, 1)));
        number.finish();
    }

    // Hands everything appended so far to the system, so that the file opens and holds it even if
    // the program is killed.
    void flush() { check_hdf5_call(H5Fflush(file_.get(), H5F_SCOPE_LOCAL), "write the file"); }

    // To be called at the end, since a destructor can't tell that the last data wasn't written.
    void finish() {
        for (const std::unique_ptr<MatMatrix>& matrix : matrices_) {
            matrix->finish();
        }
        file_.close("finish the file");
    }

private:
    static constexpr std::size_t matlab_header_bytes = 512;

    // Before matrices_: HDF5 closes a file for good only once everything in it is closed.
    Hdf5Handle file_;
    std::vector<std::unique_ptr<MatMatrix>> matrices_;

    [[nodiscard]] static hid_t create_file(const std::filesystem::path& path) {
        // HDF5 would otherwise print each of its failures to the terminal itself.
        check_hdf5_call(H5Eset_auto2(H5E_DEFAULT, nullptr, nullptr), "silence HDF5");
        const Hdf5Handle creation(H5Pcreate(H5P_FILE_CREATE), H5Pclose, "describe a file");
        check_hdf5_call(H5Pset_userblock(creation.get(), matlab_header_bytes),
                        "reserve MATLAB's header");
        const hid_t file = H5Fcreate(path.c_str(), H5F_ACC_EXCL, creation.get(), H5P_DEFAULT);
        check_hdf5_call(file, "create the file");
        return file;
    }

    // HDF5 reserves these bytes and never writes to them.
    static void write_matlab_header(const std::filesystem::path& path) {
        constexpr std::size_t text_bytes = 116;
        constexpr std::size_t version_offset = 124;
        // The version, 0x0200, and the mark that its bytes are in little-endian order.
        constexpr std::array<char, 4> version_and_byte_order{0x00, 0x02, 'I', 'M'};

        std::array<char, matlab_header_bytes> header{};
        const std::string text = std::format(
            "MATLAB 7.3 MAT-file, Platform: Falcon, Created on: {:%a %b %d %H:%M:%S %Y} "
            "HDF5 schema 1.00 .",
            std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
        if (text.size() > text_bytes) {
            throw std::logic_error("the text of MATLAB's header is too long");
        }
        std::ranges::fill_n(header.begin(), text_bytes, ' ');
        std::ranges::copy(text, header.begin());
        std::ranges::copy(version_and_byte_order, header.begin() + version_offset);

        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        file.write(header.data(), header.size());
        file.close();
        if (!file) {
            throw std::runtime_error("can't write MATLAB's header into the file");
        }
    }
};
