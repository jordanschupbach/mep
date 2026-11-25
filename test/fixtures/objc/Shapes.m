#import "Shapes.h"

@implementation Shape {
    double _scale;
}

- (instancetype)initWithName:(NSString *)name sides:(NSInteger)sides {
    self = [super init];
    if (self) {
        _name = [name copy];
        _sides = sides;
        _scale = 1.0;
    }
    return self;
}

+ (instancetype)unitSquare {
    return [[self alloc] initWithName:@"square" sides:4];
}

- (double)area {
    return _scale * _scale;
}

- (void)scaleBy:(double)factor around:(double)x y:(double)y {
    _scale *= factor;
    (void)x;
    (void)y;
}
@end

double ShapePerimeter(Shape *shape, double scale) {
    return shape.sides * scale;
}
