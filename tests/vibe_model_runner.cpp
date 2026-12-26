// The ViBe model's background image: the average of its samples once it has a
// model, and nothing before its first frame or after a new sample count, until
// the next frame makes the model again.
//
// usage: spc_vibe_model_tests

#include <bgs/vibe/Vibe.hpp>

#include <opencv2/core.hpp>

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    std::printf("  %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

}  // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    using spclib::bgs::Vibe;
    using spclib::bgs::VibeParams;

    Vibe vibe(VibeParams(), 2);
    vibe.get_parameters().set_bg_samples(8);

    cv::Mat bg;
    vibe.get_background_image(bg);
    check(bg.empty(), "no background before the first frame");

    const cv::Mat frame(48, 64, CV_8UC3, cv::Scalar(40, 90, 200));
    cv::Mat mask;
    vibe.apply(frame, mask);
    vibe.get_background_image(bg);
    check(bg.size() == frame.size() && bg.type() == CV_8UC3 &&
              cv::norm(bg, frame, cv::NORM_INF) <= 1.0,
          "after a flat frame, the background is that frame");

    vibe.get_parameters().set_bg_samples(32);
    cv::Mat after;
    vibe.get_background_image(after);
    check(after.empty(), "no background after a larger sample count, until the next frame");

    vibe.apply(frame, mask);
    vibe.get_background_image(after);
    check(after.size() == frame.size() && cv::norm(after, frame, cv::NORM_INF) <= 1.0,
          "and the frame again once the next frame has made the model");

    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
