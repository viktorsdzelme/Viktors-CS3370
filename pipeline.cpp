#include <array>
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <mutex>
#include <queue>
#include <random>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>
using namespace std;

class OrderPipeline {
    struct Order {
        int id;
        long long cents;
        int region;
    };

    static constexpr int nProducers = 5, nFilters = 4, nRouters = 5;
    static constexpr int ordersPerProducer = 200;
    static constexpr long long minCents = 15000;

    inline static queue<Order> raw, validated;
    inline static mutex rawMx, valMx, idMx, errMx;
    inline static condition_variable rawCv, valCv;
    inline static unordered_set<int> seenIds;
    inline static atomic<int> nextId{1};
    inline static atomic<int> validCount{0}, invalidCount{0};

    inline static array<int, nRouters> regionCount{};
    inline static array<long long, nRouters> regionCents{};
    inline static const array<string, nRouters> regionNames{
        "West", "Central", "East", "North", "South"};

    static void logError(const string& msg) {
        lock_guard lk(errMx);
        cerr << msg << endl;
    }

    static string money(long long cents) {
        ostringstream os;
        os << cents / 100 << '.' << setw(2) << setfill('0') << cents % 100;
        return os.str();
    }

    static void producer(int idx) {
        mt19937 gen(random_device{}() + idx);
        uniform_int_distribution<long long> amount(1000, 50000);
        uniform_int_distribution<int> region(0, nRouters - 1);
        for (int i = 0; i < ordersPerProducer; ++i) {
            Order o{nextId.fetch_add(1), amount(gen), region(gen)};
            {
                lock_guard lk(rawMx);
                raw.push(o);
            }
            rawCv.notify_one();
        }
    }

    static bool isValid(const Order& o) {
        if (o.id <= 0 || o.cents < minCents) return false;
        lock_guard lk(idMx);
        return seenIds.insert(o.id).second;
    }

    static void filter(stop_token st, int) {
        for (;;) {
            Order o;
            {
                unique_lock lk(rawMx);
                rawCv.wait(lk, [&] { return !raw.empty() || st.stop_requested(); });
                if (raw.empty()) break;
                o = raw.front();
                raw.pop();
            }
            if (!isValid(o)) { ++invalidCount; continue; }
            try {
                {
                    lock_guard lk(valMx);
                    validated.push(o);
                }
                ++validCount;
                valCv.notify_all();
            } catch (const exception& e) {
                logError(string("Filter: queue push failed: ") + e.what());
                ++invalidCount;
            }
        }
    }

    static bool tryOpen(ofstream& out, const string& name, ios::openmode mode) {
        try {
            out.clear();
            out.exceptions(ios::failbit | ios::badbit);
            out.open(name, mode);
            return true;
        } catch (const ios_base::failure& e) {
            logError("Router: cannot open " + name + ": " + e.what());
            return false;
        }
    }

    static bool flush(ofstream& out, vector<Order>& pending) {
        try {
            for (const auto& o : pending)
                out << o.id << ',' << money(o.cents) << '\n';
            out.flush();
            pending.clear();
            return true;
        } catch (const ios_base::failure& e) {
            logError(string("Router: write failed: ") + e.what());
            try { out.close(); } catch (...) {}
            return false;
        }
    }

    static void router(stop_token st, int region) {
        const string name = "region_" + to_string(region) + ".txt";
        ofstream out;
        bool everOpened = false;
        bool isOpen = tryOpen(out, name, ios::out | ios::trunc);
        everOpened = isOpen;
        vector<Order> pending;

        for (;;) {
            Order o;
            {
                unique_lock lk(valMx);
                valCv.wait(lk, [&] {
                    return (!validated.empty() && validated.front().region == region)
                        || (st.stop_requested() && validated.empty());
                });
                if (validated.empty()) break;
                o = validated.front();
                validated.pop();
            }
            valCv.notify_all();

            ++regionCount[region];
            regionCents[region] += o.cents;
            pending.push_back(o);

            if (!isOpen && pending.size() % 10 == 0)
                isOpen = tryOpen(out, name, everOpened ? ios::app : ios::out | ios::trunc);
            if (isOpen) {
                isOpen = flush(out, pending);
                everOpened = everOpened || isOpen;
            }
        }

        if (!pending.empty()) {
            if (!isOpen) isOpen = tryOpen(out, name, everOpened ? ios::app : ios::out | ios::trunc);
            if (!isOpen || !flush(out, pending))
                logError("Router " + to_string(region) + ": " +
                         to_string(pending.size()) + " orders could not be written");
        }
    }

    static void stopAll(vector<jthread>& threads, mutex& mx, condition_variable& cv) {
        {
            lock_guard lk(mx);
            for (auto& t : threads) t.request_stop();
        }
        cv.notify_all();
        for (auto& t : threads) t.join();
    }

public:
    static void run() {
        vector<jthread> producers, filters, routers;

        for (int i = 0; i < nRouters; ++i) routers.emplace_back(router, i);
        for (int i = 0; i < nFilters; ++i) filters.emplace_back(filter, i);
        for (int i = 0; i < nProducers; ++i) producers.emplace_back(producer, i);

        for (auto& p : producers) p.join();
        stopAll(filters, rawMx, rawCv);
        stopAll(routers, valMx, valCv);

        report();
    }

    static void report() {
        cout << "Order Processing Pipeline Results\n"
                "==================================\n";
        for (int r = 0; r < nRouters; ++r)
            cout << "Region " << r << " (" << regionNames[r] << "): "
                 << regionCount[r] << " orders, Total Revenue: $"
                 << fixed << setprecision(2) << regionCents[r] / 100.0 << '\n';
        cout << "Total Valid Orders: " << validCount << '\n'
             << "Total Invalid Orders: " << invalidCount << '\n'
             << "Pipeline processing completed successfully." << endl;
    }
};

int main() {
    OrderPipeline::run();
}
