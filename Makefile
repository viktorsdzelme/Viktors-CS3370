CXX      = g++
CXXFLAGS = -std=c++20 -Wall -Wextra -pthread

pipeline: pipeline.cpp
	$(CXX) $(CXXFLAGS) pipeline.cpp -o pipeline

run: pipeline
	./pipeline

clean:
	rm -f pipeline
