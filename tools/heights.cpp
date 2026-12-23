// tessera_heights: heights in a national grid, as GeoTIFFs or a zip of them, made into one file of tiles
// that the map takes for its hills.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <vio/run.h>

#include <convert/copy.h>
#include <convert/heights.h>

namespace
{
constexpr std::string_view usage = R"(tessera_heights [options] <file.zip or file.tif>... <out.pmtiles>

Makes the heights in GeoTIFFs into tiles, for TESSERA_HEIGHTS. They are to be 32-bit
floating point, in metres of a UTM zone. Where they end they go over into the world's.

  --credit <text>          whose data it is, which the map then says
  --within <s,w,n,e>       only what is between these degrees
  --zoom <n>               the deepest zoom; without it, as deep as the heights are fine
  --over <metres>          how far in they go over into the world's heights (3000)
  --parts <n>              heights are rounded to 1/n of a metre, and more so further out:
                           1, 2, 4 ... 256 (8)
  --jobs <n>               how many things at once; each takes up to half a gigabyte

tessera_heights copy [--resume] <file.pmtiles> <folder or s3://bucket/name?region=...>

Puts those tiles where objects are kept, each as one of its own: that is what TESSERA_HEIGHTS
is best given there. It signs in to S3 as the aws tool does. --resume goes on with a copy that
was stopped.
)";

bool number(std::string_view text, auto &to)
{
  const auto got = std::from_chars(text.data(), text.data() + text.size(), to);
  return got.ec == std::errc() && got.ptr == text.data() + text.size();
}

std::function<void(const std::string &)> teller()
{
  return [start = std::chrono::steady_clock::now()](const std::string &what)
  {
    std::println("{:5.0f} s  {}", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), what);
    std::fflush(stdout);
  };
}

int copy(std::vector<std::string> words)
{
  tessera::convert::copy_config_t config{.say = teller()};
  config.resume = std::erase(words, "--resume") > 0;
  if (words.size() != 2 || words[0].starts_with("--"))
  {
    std::print(stderr, "{}", usage);
    return 2;
  }
  config.from = words[0];
  config.to = words[1];
  return vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      const auto done = co_await tessera::convert::copy_to_objects(loop, config);
      if (!done)
      {
        std::println(stderr, "{}", done.error());
        co_return 1;
      }
      config.say(std::format("done: {} objects, {:.2f} GB; {} were there", done->objects, double(done->bytes) / 1e9, done->left_out));
      co_return 0;
    });
}

int run(int argc, char **argv)
{
  if (argc > 1 && std::string_view(argv[1]) == "copy")
    return copy({argv + 2, argv + argc});
  tessera::convert::heights_config_t config;
  config.jobs = std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 8);
  std::vector<std::string> names;
  const std::vector<std::string> words(argv + 1, argv + argc);
  for (std::size_t i = 0; i < words.size(); ++i)
  {
    if (!words[i].starts_with("--"))
    {
      names.push_back(words[i]);
      continue;
    }
    const auto &option = words[i];
    const std::string value = ++i < words.size() ? words[i] : "";
    bool good = !value.empty();
    if (option == "--credit")
      config.credit = value;
    else if (option == "--zoom")
      good = number(value, config.zoom_most);
    else if (option == "--over")
      good = number(value, config.over);
    else if (option == "--parts")
      good = number(value, config.parts);
    else if (option == "--jobs")
      good = number(value, config.jobs) && config.jobs > 0;
    else if (option == "--within")
    {
      double corners[4] = {};
      std::size_t at = 0;
      for (auto &corner : corners)
      {
        const auto end = std::min(value.find(',', at), value.size());
        good = good && at <= value.size() && number(std::string_view(value).substr(at, end - at), corner);
        at = end + 1;
      }
      config.within = {{corners[0], corners[1]}, {corners[2], corners[3]}};
    }
    else
      good = false;
    if (!good)
    {
      std::print(stderr, "{} {}: not understood\n\n{}", option, value, usage);
      return 2;
    }
  }
  if (names.size() < 2)
  {
    std::print(stderr, "{}", usage);
    return 2;
  }
  config.to = names.back();
  names.pop_back();
  for (const auto &name : names)
  {
    std::expected<std::vector<tessera::convert::packed_file_t>, std::string> files;
    if (name.ends_with(".zip"))
      files = tessera::convert::list_zip(name);
    else
      files = tessera::convert::lone_file(name).transform([](auto file) { return std::vector{std::move(file)}; });
    if (!files)
    {
      std::println(stderr, "{}", files.error());
      return 1;
    }
    std::ranges::copy_if(*files, std::back_inserter(config.files), [](const auto &file) { return file.name.ends_with(".tif") || file.name.ends_with(".tiff"); });
  }
  config.say = teller();
  return vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      const auto world = tessera::make_http_source(loop, tessera::terrain_tiles());
      config.world = world.get();
      const auto say = config.say;
      const auto done = co_await tessera::convert::convert_heights(loop, std::move(config));
      if (!done)
      {
        std::println(stderr, "{}", done.error());
        co_return 1;
      }
      say(std::format("done: {} tiles to zoom {} from {} files, {} of them different and {} with some of the world's in them; {:.2f} GB", done->tiles, done->zoom_most, done->files, done->contents, done->mixed, double(done->bytes) / 1e9));
      co_return 0;
    });
}
} // namespace

int main(int argc, char **argv)
{
  return run(argc, argv);
}
