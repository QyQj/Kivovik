export module kivovik.session:runtime;

namespace kivovik {
// Construct after the application and destroy after all session producers.
export class SessionRuntime {
public:
    SessionRuntime();
    ~SessionRuntime();
    SessionRuntime(const SessionRuntime&) = delete;
    SessionRuntime& operator=(const SessionRuntime&) = delete;
};
}
