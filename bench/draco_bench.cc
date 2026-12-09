#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include "draco/compression/decode.h"
#include "draco/compression/encode.h"
#include "draco/compression/expert_encode.h"
#include "draco/compression/config/encoder_options.h"
#include "draco/core/decoder_buffer.h"
#include "draco/core/encoder_buffer.h"
#include "draco/io/mesh_io.h"
#include "draco/mesh/mesh.h"

namespace {

using clock_ = std::chrono::steady_clock;

double Ms(clock_::time_point start, clock_::time_point end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}

bool ReadBinaryFile(const std::string &path, std::vector<char> *out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  file.seekg(0, std::ios::beg);
  out->resize(static_cast<size_t>(size));
  file.read(out->data(), size);
  return file.good() || file.eof();
}

bool WriteBinaryFile(const std::string &path, const std::vector<char> &data) {
  std::ofstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  file.write(data.data(), static_cast<std::streamsize>(data.size()));
  return file.good();
}

struct Config {
  std::string name;
  int encoding_speed = 0;
  int decoding_speed = 0;
  int pos_bits = 11;
  int tex_bits = 10;
  int normal_bits = 8;
  int generic_bits = 8;
  int submethod = -1;  // -1 = auto, 0 = standard, 2 = valence
  int built_in_compression = -1;  // -1 = default, 0/1 = force
  int prediction = -1;  // -1 = auto, applied to every attribute
  int pos_prediction = -1;  // -1 = auto, overrides position attribute only
  std::vector<std::pair<std::string, int>> global_opts;
};

void ApplyQuantization(draco::ExpertEncoder *encoder, const draco::Mesh &mesh,
                       const Config &config) {
  for (int i = 0; i < mesh.num_attributes(); ++i) {
    const auto type = mesh.attribute(i)->attribute_type();
    int bits = config.generic_bits;
    if (type == draco::GeometryAttribute::POSITION) {
      bits = config.pos_bits;
    } else if (type == draco::GeometryAttribute::TEX_COORD) {
      bits = config.tex_bits;
    } else if (type == draco::GeometryAttribute::NORMAL) {
      bits = config.normal_bits;
    }
    if (bits >= 0) {
      encoder->SetAttributeQuantization(i, bits);
    }
  }
}

std::unique_ptr<draco::Mesh> DecodeBuffer(const std::vector<char> &data) {
  draco::DecoderBuffer buffer;
  buffer.Init(data.data(), data.size());
  draco::Decoder decoder;
  auto result = decoder.DecodeMeshFromBuffer(&buffer);
  if (!result.ok()) {
    std::cerr << "decode failed: " << result.status().error_msg() << "\n";
    return nullptr;
  }
  return std::move(result).value();
}

int RunBench(const std::string &input, const std::string &out_dir,
             const std::vector<Config> &configs, int repeats) {
  auto mesh_result = draco::ReadMeshFromFile(input);
  if (!mesh_result.ok()) {
    std::cerr << "failed to read " << input << ": "
              << mesh_result.status().error_msg() << "\n";
    return 1;
  }
  std::unique_ptr<draco::Mesh> mesh = std::move(mesh_result).value();
  std::printf("%-14s %10s %10s %10s %10s\n", "config", "bytes", "enc_ms",
              "dec_ms", "dec_p50");
  for (const Config &config : configs) {
    draco::EncoderBuffer encoded;
    draco::ExpertEncoder encoder(*mesh);
    encoder.SetSpeedOptions(config.encoding_speed, config.decoding_speed);
    ApplyQuantization(&encoder, *mesh, config);
    if (config.submethod >= 0) {
      encoder.SetEncodingSubmethod(config.submethod);
    }
    if (config.built_in_compression >= 0) {
      encoder.SetUseBuiltInAttributeCompression(
          config.built_in_compression != 0);
    }
    if (config.prediction >= 0) {
      for (int i = 0; i < mesh->num_attributes(); ++i) {
        encoder.SetAttributePredictionScheme(i, config.prediction);
      }
    }
    if (config.pos_prediction >= 0) {
      const int pos_id =
          mesh->GetNamedAttributeId(draco::GeometryAttribute::POSITION);
      if (pos_id >= 0) {
        encoder.SetAttributePredictionScheme(pos_id,
                                             config.pos_prediction);
      }
    }
    for (const auto &opt : config.global_opts) {
      encoder.options().SetGlobalInt(opt.first, opt.second);
    }
    const auto enc_start = clock_::now();
    const draco::Status enc_status = encoder.EncodeToBuffer(&encoded);
    const auto enc_end = clock_::now();
    if (!enc_status.ok()) {
      std::cerr << config.name << ": encode failed: "
                << enc_status.error_msg() << "\n";
      return 1;
    }
    const std::vector<char> data(encoded.data(),
                                 encoded.data() + encoded.size());
    if (!out_dir.empty()) {
      WriteBinaryFile(out_dir + "/" + config.name + ".drc", data);
    }
    std::vector<double> dec_times;
    dec_times.reserve(repeats);
    for (int i = 0; i < repeats; ++i) {
      const auto start = clock_::now();
      std::unique_ptr<draco::Mesh> decoded = DecodeBuffer(data);
      const auto end = clock_::now();
      if (!decoded) {
        return 1;
      }
      dec_times.push_back(Ms(start, end));
    }
    std::sort(dec_times.begin(), dec_times.end());
    const double total =
        std::accumulate(dec_times.begin(), dec_times.end(), 0.0);
    std::printf("%-14s %10zu %10.3f %10.3f %10.3f\n", config.name.c_str(),
                data.size(), Ms(enc_start, enc_end),
                total / static_cast<double>(repeats),
                dec_times[repeats / 2]);
  }
  return 0;
}

double AttributeDelta(const draco::PointAttribute &a,
                      const draco::PointAttribute &b,
                      draco::AttributeValueIndex index_a,
                      draco::AttributeValueIndex index_b, int components) {
  float va[4] = {0, 0, 0, 0};
  float vb[4] = {0, 0, 0, 0};
  a.ConvertValue<float>(index_a, a.num_components(), va);
  b.ConvertValue<float>(index_b, b.num_components(), vb);
  double delta = 0.0;
  for (int c = 0; c < components; ++c) {
    delta = std::max(delta, static_cast<double>(std::abs(va[c] - vb[c])));
  }
  return delta;
}

int RunVerify(const std::string &original_path, const std::string &drc_path) {
  auto original_result = draco::ReadMeshFromFile(original_path);
  if (!original_result.ok()) {
    std::cerr << "failed to read original: "
              << original_result.status().error_msg() << "\n";
    return 1;
  }
  std::unique_ptr<draco::Mesh> original =
      std::move(original_result).value();
  std::vector<char> data;
  if (!ReadBinaryFile(drc_path, &data)) {
    std::cerr << "failed to read " << drc_path << "\n";
    return 1;
  }
  std::unique_ptr<draco::Mesh> decoded = DecodeBuffer(data);
  if (!decoded) {
    return 1;
  }
  if (original->num_faces() != decoded->num_faces() ||
      original->num_attributes() != decoded->num_attributes()) {
    std::printf("MISMATCH topology counts: orig(f=%u p=%u a=%d) dec(f=%u "
                "p=%u a=%d)\n",
                original->num_faces(), original->num_points(),
                original->num_attributes(), decoded->num_faces(),
                decoded->num_points(), decoded->num_attributes());
    return 2;
  }
  double worst = 0.0;
  for (int att_index = 0; att_index < original->num_attributes();
       ++att_index) {
    const draco::PointAttribute *ao = original->attribute(att_index);
    const draco::PointAttribute *ad =
        decoded->GetNamedAttribute(ao->attribute_type());
    if (ad == nullptr) {
      std::printf("MISMATCH missing decoded attribute type %d\n",
                  static_cast<int>(ao->attribute_type()));
      return 2;
    }
    if (ao->attribute_type() != ad->attribute_type() ||
        ao->num_components() != ad->num_components()) {
      std::printf("MISMATCH attribute %d descriptor\n", att_index);
      return 2;
    }
    for (uint32_t face = 0; face < original->num_faces(); ++face) {
      const auto &fo = original->face(draco::FaceIndex(face));
      const auto &fd = decoded->face(draco::FaceIndex(face));
      for (int corner = 0; corner < 3; ++corner) {
        const double delta = AttributeDelta(
            *ao, *ad, ao->mapped_index(fo[corner]),
            ad->mapped_index(fd[corner]), ao->num_components());
        worst = std::max(worst, delta);
      }
    }
  }
  std::printf("OK faces=%u points=%u attributes=%d max_attribute_delta=%.9g\n",
              original->num_faces(), original->num_points(),
              original->num_attributes(), worst);
  return 0;
}

int RunMemcheck(const std::string &drc_path, int iterations) {
  std::vector<char> data;
  if (!ReadBinaryFile(drc_path, &data)) {
    std::cerr << "failed to read " << drc_path << "\n";
    return 1;
  }
  for (int i = 0; i < iterations; ++i) {
    std::unique_ptr<draco::Mesh> decoded = DecodeBuffer(data);
    if (!decoded) {
      return 1;
    }
    if ((i + 1) % 100 == 0) {
      std::printf("iter %d/%d rss_kb=", i + 1, iterations);
      std::ifstream status("/proc/self/status");
      std::string line;
      while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
          std::printf("%s", line.substr(6).c_str());
          break;
        }
      }
      std::printf("\n");
    }
  }
  return 0;
}

int RunProfileDecode(const std::string &drc_path, int iterations) {
  std::vector<char> data;
  if (!ReadBinaryFile(drc_path, &data)) {
    std::cerr << "failed to read " << drc_path << "\n";
    return 1;
  }
  for (int i = 0; i < iterations; ++i) {
    draco::DecoderBuffer buffer;
    buffer.Init(data.data(), data.size());
    draco::Decoder decoder;
    auto result = decoder.DecodeMeshFromBuffer(&buffer);
    if (!result.ok()) {
      std::cerr << "decode failed\n";
      return 1;
    }
    volatile int faces = result.value()->num_faces();
    (void)faces;
  }
  return 0;
}

int RunDecodeMicro(const std::string &drc_path, int iterations) {
  std::vector<char> data;
  if (!ReadBinaryFile(drc_path, &data)) {
    std::cerr << "failed to read " << drc_path << "\n";
    return 1;
  }
  // Warm up caches and allocator paths.
  for (int i = 0; i < 50; ++i) {
    auto warmed = DecodeBuffer(data);
    if (!warmed) {
      return 1;
    }
  }
  std::vector<double> times;
  times.reserve(iterations);
  for (int i = 0; i < iterations; ++i) {
    const auto start = clock_::now();
    auto decoded = DecodeBuffer(data);
    const auto end = clock_::now();
    if (!decoded) {
      return 1;
    }
    times.push_back(Ms(start, end));
  }
  std::sort(times.begin(), times.end());
  const double total = std::accumulate(times.begin(), times.end(), 0.0);
  std::printf("%s n=%d min=%.4f p50=%.4f mean=%.4f max=%.4f ms\n",
              drc_path.c_str(), iterations, times.front(),
              times[iterations / 2], total / iterations, times.back());
  return 0;
}

int RunCompare(const std::string &drc_a, const std::string &drc_b) {
  std::vector<char> data_a;
  std::vector<char> data_b;
  if (!ReadBinaryFile(drc_a, &data_a) || !ReadBinaryFile(drc_b, &data_b)) {
    std::cerr << "failed to read inputs\n";
    return 1;
  }
  if (data_a.size() != data_b.size() ||
      std::memcmp(data_a.data(), data_b.data(), data_a.size()) != 0) {
    std::printf("BITSTREAM MISMATCH sizes %zu vs %zu\n", data_a.size(),
                data_b.size());
    return 2;
  }
  std::unique_ptr<draco::Mesh> mesh_a = DecodeBuffer(data_a);
  std::unique_ptr<draco::Mesh> mesh_b = DecodeBuffer(data_b);
  if (!mesh_a || !mesh_b) {
    return 1;
  }
  if (mesh_a->num_faces() != mesh_b->num_faces() ||
      mesh_a->num_points() != mesh_b->num_points() ||
      mesh_a->num_attributes() != mesh_b->num_attributes()) {
    std::printf("DECODE MISMATCH counts\n");
    return 2;
  }
  for (uint32_t face = 0; face < mesh_a->num_faces(); ++face) {
    for (int corner = 0; corner < 3; ++corner) {
      if (mesh_a->face(draco::FaceIndex(face))[corner].value() !=
          mesh_b->face(draco::FaceIndex(face))[corner].value()) {
        std::printf("DECODE MISMATCH face %u corner %d\n", face, corner);
        return 2;
      }
    }
  }
  double worst = 0.0;
  for (int att = 0; att < mesh_a->num_attributes(); ++att) {
    const draco::PointAttribute *a = mesh_a->attribute(att);
    const draco::PointAttribute *b = mesh_b->attribute(att);
    if (a->num_components() != b->num_components() ||
        a->data_type() != b->data_type()) {
      std::printf("DECODE MISMATCH attribute %d descriptor\n", att);
      return 2;
    }
    for (uint32_t point = 0; point < mesh_a->num_points(); ++point) {
      worst = std::max(
          worst,
          AttributeDelta(*a, *b, a->mapped_index(draco::PointIndex(point)),
                         b->mapped_index(draco::PointIndex(point)),
                         a->num_components()));
    }
  }
  std::printf("BITSTREAM IDENTICAL (%zu bytes); decode identical, "
              "faces=%u points=%u max_delta=%.9g\n",
              data_a.size(), mesh_a->num_faces(), mesh_a->num_points(),
              worst);
  return worst == 0.0 ? 0 : 2;
}

int RunOneshotDecode(const std::string &drc_path) {
  std::vector<char> data;
  if (!ReadBinaryFile(drc_path, &data)) {
    std::cerr << "failed to read " << drc_path << "\n";
    return 1;
  }
  std::unique_ptr<draco::Mesh> decoded = DecodeBuffer(data);
  if (!decoded) {
    return 1;
  }
  std::printf("decoded faces=%u points=%u attributes=%d\n",
              decoded->num_faces(), decoded->num_points(),
              decoded->num_attributes());
  return 0;
}

int RunMemcheckMixed(const std::vector<std::string> &paths, int iterations) {
  std::vector<std::vector<char>> blobs;
  blobs.reserve(paths.size());
  for (const std::string &path : paths) {
    std::vector<char> data;
    if (!ReadBinaryFile(path, &data)) {
      std::cerr << "failed to read " << path << "\n";
      return 1;
    }
    blobs.push_back(std::move(data));
  }
  for (int i = 0; i < iterations; ++i) {
    std::unique_ptr<draco::Mesh> decoded = DecodeBuffer(blobs[i % blobs.size()]);
    if (!decoded) {
      return 1;
    }
    if ((i + 1) % 100 == 0) {
      std::printf("iter %d/%d rss_kb=", i + 1, iterations);
      std::ifstream status("/proc/self/status");
      std::string line;
      while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
          std::printf("%s", line.substr(6).c_str());
          break;
        }
      }
      std::printf("\n");
    }
  }
  return 0;
}

Config ParseConfig(const std::string &spec) {
  Config config;
  config.name = spec;
  if (spec.rfind("cl", 0) == 0) {
    const int level = std::atoi(spec.c_str() + 2);
    config.encoding_speed = 10 - level;
    config.decoding_speed = 10 - level;
    return config;
  }
  const char *cursor = spec.c_str();
  auto read_field = [&cursor](const char *tag) -> int {
    const size_t tag_len = std::strlen(tag);
    if (std::strncmp(cursor, tag, tag_len) != 0) {
      return -1;
    }
    cursor += tag_len;
    const int value = std::atoi(cursor);
    while (*cursor != '\0' && *cursor != ',') {
      ++cursor;
    }
    if (*cursor == ',') {
      ++cursor;
    }
    return value;
  };
  auto read_opt = [&cursor, &spec, &config]() -> bool {
    if (std::strncmp(cursor, "opt:", 4) != 0) {
      return false;
    }
    cursor += 4;
    while (*cursor != '\0') {
      const char *eq = std::strchr(cursor, '=');
      const char *end = eq == nullptr ? nullptr : std::strchr(eq, ',');
      if (eq == nullptr) {
        std::cerr << "bad opt spec: " << spec << "\n";
        std::exit(1);
      }
      config.global_opts.emplace_back(std::string(cursor, eq),
                                      std::atoi(eq + 1));
      if (end == nullptr) {
        cursor = "";
        break;
      }
      cursor = end + 1;
    }
    return true;
  };
  while (*cursor != '\0') {
    int value;
    if (read_opt()) {
      continue;
    }
    if ((value = read_field("e=")) >= 0) {
      config.encoding_speed = value;
    } else if ((value = read_field("d=")) >= 0) {
      config.decoding_speed = value;
    } else if ((value = read_field("qp=")) >= 0) {
      config.pos_bits = value;
    } else if ((value = read_field("qt=")) >= 0) {
      config.tex_bits = value;
    } else if ((value = read_field("qn=")) >= 0) {
      config.normal_bits = value;
    } else if ((value = read_field("qg=")) >= 0) {
      config.generic_bits = value;
    } else if ((value = read_field("sub=")) >= 0) {
      config.submethod = value;
    } else if ((value = read_field("bic=")) >= 0) {
      config.built_in_compression = value;
    } else if ((value = read_field("pred=")) >= 0) {
      config.prediction = value;
    } else if ((value = read_field("pp=")) >= 0) {
      config.pos_prediction = value;
    } else {
      std::cerr << "bad config field near: " << cursor << "\n";
      std::exit(1);
    }
  }
  return config;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 3) {
    std::cerr
        << "usage:\n"
        << "  draco_bench bench <input> <out_dir> <repeats> <config...>\n"
        << "  draco_bench verify <original> <file.drc>\n"
        << "  draco_bench memcheck <file.drc> <iterations>\n"
        << "  draco_bench micro <file.drc> <iterations>\n"
        << "  draco_bench compare <a.drc> <b.drc>\n"
        << "config: cl<0..10> or e=<0..10>,d=<0..10>[,qp=][,qt=][,qn=]\n";
    return 1;
  }
  const std::string mode = argv[1];
  if (mode == "bench") {
    if (argc < 6) {
      std::cerr << "bench requires input out_dir repeats config...\n";
      return 1;
    }
    std::vector<Config> configs;
    for (int i = 5; i < argc; ++i) {
      configs.push_back(ParseConfig(argv[i]));
    }
    return RunBench(argv[2], argv[3], configs, std::atoi(argv[4]));
  }
  if (mode == "verify") {
    return RunVerify(argv[2], argv[3]);
  }
  if (mode == "memcheck") {
    return RunMemcheck(argv[2], argc > 3 ? std::atoi(argv[3]) : 1000);
  }
  if (mode == "profdecode") {
    return RunProfileDecode(argv[2], argc > 3 ? std::atoi(argv[3]) : 1000);
  }
  if (mode == "micro") {
    return RunDecodeMicro(argv[2], argc > 3 ? std::atoi(argv[3]) : 500);
  }
  if (mode == "compare") {
    return RunCompare(argv[2], argv[3]);
  }
  if (mode == "oneshot") {
    return RunOneshotDecode(argv[2]);
  }
  if (mode == "memcheck_mixed") {
    std::vector<std::string> paths;
    for (int i = 2; i < argc - 1; ++i) {
      paths.push_back(argv[i]);
    }
    return RunMemcheckMixed(paths, std::atoi(argv[argc - 1]));
  }
  std::cerr << "unknown mode: " << mode << "\n";
  return 1;
}
