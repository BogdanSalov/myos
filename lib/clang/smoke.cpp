#include <iostream>
#include <stdexcept>
#include <vector>

int main()
{
    std::vector<int> v{1, 2, 3};
    try {
        throw std::runtime_error("native clang C++");
    } catch (const std::exception &e) {
        std::cout << e.what() << ": " << v.at(2) << '\n';
    }
    return v.at(2) != 3;
}
